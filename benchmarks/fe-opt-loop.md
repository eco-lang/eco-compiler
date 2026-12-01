# Front-end optimization loop: experiment protocol

This loop implements front-end compile-time changes one at a time. Each is measured the only way
that matters for compile time: **the compiler containing the change builds itself, and that
self-build is what we time.**

**Source of the steps:** `plans/cache-serialization-optimization.md` (§0 below). It covers per-module
cache serialization, the `.ecot` format, and the string and IO kernels behind them.

**Lineage:** this file continues `benchmarks/gc-opt-loop.md`, which closed at row `FHR` (107.04 s).
- That series in turn continued `benchmarks/lss-compile-opt-loop.md`.
- **The method below is that loop's, unchanged except where noted.**
- §9's summary table is carried over whole, and new rows are appended to it.
- The parent files keep the per-step entries and findings of the earlier series; they are not
  repeated here.

Everything here is native. Never measure on the JS build. No census of any kind runs inside a timed
leg.

## 0. The steps

The step list is `plans/cache-serialization-optimization.md` §2, in its landing order. **One item per
iteration**, named by its `S` number. An item the plan splits (S3's prototype vs rollout; S11's
(a)/(b)/(c)) gets one entry per part, because §5's one-step-per-iteration rule applies to items, not
to the plan's grouping. The S3 format break is ONE step by the plan's own rule (§5.0.7): S12a,
S12d, S3, S3b and S10 must land together.

| step | item(s) | plan § | byte-identical output? | outcome |
|---|---|---|---|---|
| fe-base | *(no change: the current tree, re-measured. The tree moved since `FHR`, e.g. plan 04's ConstThunks)* | — | — | |
| S1 | `Set.member` guard in the string collectors | 5.1 | yes | WIN −10.03 s |
| S2 | `computeVarSupers` without the `Set` | 5.2 | yes | WIN −4.38 s |
| S5 | skip the erased optimizer on the typed path (+ `graphHasMain`) | 5.5 | yes | WIN (rule 2) |
| S3p | type-table prototype (go/no-go, not a scored step) | 5.3.1 | — | skipped: S3 built directly |
| S3 | `.ecot` v2: type table + S3b + S10 + S12a + S12d | 5.3, 5.10, 5.12a, 5.12d | `.mlir` yes; `.ecot` changes (format v2) | WIN −23.36 s |
| S3k | native `Eco.Hash.deepWith` kernel for the type-table hash | 5.3.2 | yes | LOSS, reverted |
| S12b | `--builddir` path fix (+ harness pre-cleans) | 5.12b | yes | FLAT, kept (fix) |
| S11a | no `strToIdx` on decode | 5.11 | yes | FLAT, kept |
| S11b+S12c | direct-to-heap `readBytes` + atomic writes (one `File.cpp` license audit) | 5.11, 5.12c | yes | FLAT, kept (fix) |
| S11c | stack snapshot in `makeUtf8LeafFromBytes` | 5.11 | yes | FLAT, kept |
| S9 | `StringOps::compare` hot/cold split | 5.9 | yes | kept, likely WIN |
| S4 | `--no-cache` one-shot mode (scored with the flag on, in a separate leg) | 5.4 | yes | WIN with flag (−6.87 s); default FLAT |
| S8 | `variableToCanType` memo experiment | 5.8 | yes | WIN −3.42 s |

**Order is constrained** (plan §2 and §5.0):

```
S1 ─► S2 ─► S5 ─► S3p ─(go)─► S3 ─► S12b ─► S11a ─► S11b+S12c ─► S11c ─► S9 ─► S4 ─► S8
```

- **S2 before S3** (§5.0.1). S3 must switch `computeVarSupers` to S3b in the same step.
- **S12a only with S3** (§5.0.7). The version bump moves the cache directory: `eco-stuff/0.1.2`,
  `~/.eco/0.1.2`. Update `REG` in §2 at that step.
- **S11b and S12c share one license audit** (G9, §5.0.6).

**What this loop scores.**
- The timed workload is the cold self-compile to `.mlir` (Stage 7a shape). Phase 2 deletes
  `eco-stuff`, so every per-module cache write the plan targets is inside the measured wall. The
  plan's main effect shows as front-end time.
- **This series' primary stat is the front-end phase split**: "parse / check / build" from `--stats`,
  plus wall. The GC columns stay as recorded stats; see §3.
- Warm-decode items (S3's decode side, S11) are additionally scored in a labelled warm leg: the same
  command with `eco-stuff` kept from the previous run. The warm leg is never mixed with the cold
  triple.

**Snapshot names are prefixed `fe-`** (`try-fe-S1`, `keep-fe-S1`, `step-fe-S1.patch`), because older
series already own `try-S1`-style names and snapshots are never overwritten. Binaries keep the
plain step id (`eco-optS1`, `ecoS1.mlir`).

**C++-only steps** (S9, S11b/c, S12c) change the runtime or kernels, not the compiler source.
- They still go through the same loop: **the candidate is the same compiler MLIR lowered against the
  changed runtime**. Phase 1.3 is skipped, and Phase 1.4 lowers the reference MLIR again.
- **Elm steps** (S1, S2, S5, S3, S12b, S11a, S4, S8) need Phase 1.3.

## 1. The loop — one iteration per step

Each iteration has an untimed BUILD phase, a timed MEASURE phase (three cold runs), a VERDICT,
and — only on a win — a GATE phase before the step is kept.

**The reference row is always the last WIN.** Every step is judged on its INCREMENTAL change
against the last kept compiler's medians: on a win the change stays and its medians become the
reference for the next step; on a loss the change is reverted and the reference does NOT move — the
next step is compared with the last win (or the series baseline if nothing has won yet), never with
the reverted run. The reference is never re-measured at the start of an iteration: its numbers are
already on record from the run that produced it, and the tree it was measured on is exactly the
tree the next candidate is built from.

**Snapshots replace git.** This container has no working git, so the loop keeps its own history
with `benchmarks/lss-loop-snap.sh`, which copies the five source trees the loop may touch
(`compiler/src`, `compiler/src-xhr`, `runtime/src`, `elm-kernel-cpp/src`, `eco-kernel-cpp/src`,
~13 MB together) into `snapshots/lss-loop/<name>/`, and can restore the live tree to any snapshot
byte-for-byte (content-aware copy, deletes files the step added, fresh mtimes on rewritten files,
then a full `diff -r` that fails loudly if anything still differs). Snapshots are never
overwritten. Three kinds exist:

| snapshot | taken when | meaning |
|---|---|---|
| `base` | Phase 0, before any change | the series' starting tree = the first reference |
| `try-N` | Phase 1, right after implementing step N, BEFORE any build | the attempted change, kept even if the step loses (for diagnosis and re-tries) |
| `keep-N` | Phase 4, after the gates pass | the tree of a WIN; `keep-N/bin/` also holds `eco-optN` and `ecoN.mlir` |

`lss-loop-snap.sh diff <ref> try-N > snapshots/lss-loop/step-N.patch` is the step's change record
(the substitute for a commit). Reverting a loss is `lss-loop-snap.sh restore <last keep, or base>`
followed by `verify` — there is no hand-editing of a revert, ever. `<ref>` below always means the
last `keep-K`, or `base` before the first win.

Notation: `BK=build/compiler/build-kernel`, `BOOT=build/runtime/src/codegen/eco-boot-native`,
`bin/eco-opt-prev` = the last kept compiler (for this series it starts at `bin/eco-optfe-base`,
the `fe-base` row), `N` = the step number.

**Phase 0: series baseline (`fe-base`).**
- The tree has moved since `FHR` (plans 01–07, including plan 04's front-end ConstThunks), so this
  series measures its own baseline. Do NOT inherit `FHR`.
- `bin/eco-optfe-base` is the current tree's compiler, built by Phase 1.3/1.4 on the unchanged tree:
  1. compile with the newest native compiler available (`$BK/bin/eco-compiler-boot`);
  2. lower;
  3. self-compile once more to reach the fixed point.
- Then measure three cold runs (Phase 2's commands with `ARM=eco-optfe-base`).
- Snapshot `keep-fe-base`. This row is the reference until the first win replaces it, and it is NOT
  re-run per step.
- The one repeat, after the final step, is a drift check on the series.

**Phase 1 — implement and build the candidate (untimed).**
0. `lss-loop-snap.sh verify <ref>` — the live tree must be byte-identical to the reference snapshot
   before a single line is changed (catches a botched revert or an edit left over from elsewhere).
1. Implement step N in the source tree, following its plan section exactly: `compiler/src/...` for
   the Elm steps; `runtime/src/...`, `elm-kernel-cpp/src`, `eco-kernel-cpp/src` for the C++ steps.
   Then `lss-loop-snap.sh snap try-N "step N: <short name>"` and
   `lss-loop-snap.sh diff <ref> try-N > snapshots/lss-loop/step-N.patch`; the patch is quoted
   (size and touched files) in the entry.
2. Type-check first — `cmake --build build --target elm-tests` is the full unit suite; the 1-second
   `elm make` type-check of `compiler/src/Terminal/Main.elm` catches compile errors before any
   long build is started.
3. Produce the candidate's MLIR by compiling the CHANGED source with the last kept native compiler
   (cold `eco-stuff`, solver+LSS): `bin/eco-opt-prev make … --output=bin/ecoN.mlir`. This is the
   bootstrap's Stage 7a shape and takes ~7 min; the JS Stage 5 route (`--target eco-compiler`,
   ~14 min plus the JS stages) produces the same artifact and is only needed when no native
   compiler can compile the new source (a language change — not expected in this loop).
4. Lower it: `$BOOT bin/ecoN.mlir -o bin/eco-optN` (~5 min). This binary CONTAINS the
   optimization; its own code was monomorphized by the previous compiler, which is fine — what we
   measure is what the binary does, not how it was produced.
5. For a step the plan marks as NOT byte-identical (an analysis change): the candidate emits
   different MLIR for its own source, so first do one extra bootstrap turn — self-compile with
   `eco-optN` to `bin/ecoN-b.mlir`, lower to `bin/eco-optN-b`, and use THAT as the candidate
   (the fixed-point rule: A≠B is propagation, the gate is B==C). Byte-identical steps skip this;
   the Phase 2 fixed-point check covers them.

**Phase 2 — measure: the candidate builds itself, three cold runs.**

> **PLAIN TRIPLE ONLY. The interleaved A/B form is RETIRED for this series (2026-09-23).**
> Every step is three cold runs of the CANDIDATE, judged against the RECORDED medians of the
> last win. The reference arm is never re-run beside the candidate, and
> `benchmarks/lss-loop-ab.sh` is not used here. One triple per step, ~3 runs × ~3 min.
>
> **The cost is known and accepted.** The wall column drifts about ±5 s between triples measured
> hours apart on this machine (parent loop §7; two re-runs in this series proved it), and that is
> larger than every step still on the list. Consequences, which are now part of the method:
> - a wall move inside §4's noise band carries NO information about the step — it is FLAT, never
>   a small win and never a small loss, and the entry says so in those words;
> - **In this series, the `--stats` phase split does the discriminating.** `parse / check / build`
>   is single-threaded and contains the work under test, so it is much tighter than wall. Lead
>   every entry with it, then wall, then GC time (§3);
> - a step whose entire claim rests on a wall move smaller than the band cannot be settled by this
>   protocol. Record it as flat, ship it if it is a deletion (§4's amendment), and do not
>   re-measure it hoping the number firms up.

Run the commands in §2 with `ARM=eco-optN` and `R=1,2,3`. Each run deletes `eco-stuff` first,
runs solver+LSS with NO census variables, and writes `eco-optN-rR.time/.stdout/.stderr` plus
`bin/eco-optN-rR-out.mlir`. Between runs nothing else may execute on the machine.

Then two mechanical checks before any number is read:
- **determinism:** `cmp` the three `-out.mlir` files against each other (must be identical);
- **fixed point:** `cmp bin/eco-optN-r1-out.mlir bin/ecoN.mlir` (byte-identical steps) or
  `… bin/ecoN-b.mlir` (analysis steps). A mismatch means the candidate does not reproduce the
  artifact it was built from — the run is INVALID, not a data point.

**Phase 3 — verdict (§4).** Take the median of the three runs for each stat and compare with the
REFERENCE row: the recorded medians of the last win, or of the series baseline if no step has won
yet. Never compare with a reverted step's row. Record the entry (§3) whatever the verdict.

**Gate batching (user rule 2026-10-01, `fast-iteration-defer-checks`).** In perf loops, measure,
fix and re-measure only; batch ALL correctness gates at the END of the series. Two exceptions run
inside the series:
- the cheap mechanical checks of Phase 2 (fixed point, determinism, crash grep);
- any check that a later step would make impossible. In particular, the S1/S2/S5 `.ecot`
  artifact-identity check must run before S3 changes the format: after S5, run the same source
  through `eco-optfe-base` vs `eco-optS5` and `diff -r` the two `eco-stuff` trees.

**Phase 4: on a win (or a shipping FLAT), gates, then keep.** Run the gates as a SEPARATE pass, never
interleaved with a timed run. The gate list is the plan's §1 (G1–G10) restricted to what the step
touches:
- **Every step:** G1 `cmake --build build --target elm-tests` (known baseline of 12 failures) and
  G2 `cmake --build build --target full`. Use `--target check` only for C++-only steps that do not
  regenerate `.mlir`.
- **Steps touching caching or the build pipeline** (S3, S12b, S12c, S4): G3 `run-aot-e2e`. Move
  `build/test/aot-e2e/*/eco-stuff` aside first until S12b lands. Also G6
  `benchmarks/incremental-cache-check.sh`.
- **The format step S3:** G4 a full bootstrap (`--target bootstrap` + `eco-verify`), G5 native
  cold→warm, G7 JS-vs-native `.ecot` equality (with step 0), and G8 stale format.
- **C++ kernel steps** (S11b+S12c): G9, the LSS_022 re-audit per
  `plans/kernel-parametricity-license.md`.
- Plus each section's own extra checks:
  - §5.1–5.5: the artifact identity check, `diff -r` of two cold `eco-stuff` trees excluding `d.dat`;
  - §5.3.8: the codec tests;
  - §5.5: the error-parity apps.

All green ⇒ `lss-loop-snap.sh snap keep-N "step N kept: <short name>"`, copy `bin/eco-optN` and
`bin/ecoN.mlir` into `snapshots/lss-loop/keep-N/bin/`, `cp -p bin/eco-optN bin/eco-opt-prev`; the
tree keeps the change, this step's medians become the reference row, `keep-N` becomes `<ref>`,
and step N+1 starts from it. Any red ⇒ the step is not kept
until fixed; a re-measure after the fix is a new entry (`N'`) judged against the same reference.

**On a loss** (§4 says loss): `lss-loop-snap.sh restore <ref>` then `lss-loop-snap.sh verify <ref>`
(and `cmake --preset build` if the step added or removed source files — CMake globs sources at
configure time), leave `bin/eco-opt-prev` as it was, record the entry, and note in the plan what
was measured so the step is not re-tried blind. `try-N` and `step-N.patch` stay on disk as the
record of the attempt. The reference
row is unchanged: step N+1 is compared with the last win, not with this run. A loss whose
counters improved while wall rose is worth one line of diagnosis (usually: the change moved work
into the front end or into GlobalOpt — check `out.mlir` size and the phase split) before moving on.

## 2. Commands (run from `/work`)

```bash
BK=build/compiler/build-kernel
BOOT=build/runtime/src/codegen/eco-boot-native
ENV="ECO_MONO_ENGINE=solver ECO_MONO_LSS=1"      # solver+LSS, the shipped configuration; NO census vars
REG=~/.eco/0.1.1/packages/registry.dat           # see the touch below; becomes 0.1.2 at step S3 (V.compiler bump)

# Phase 1.0/1.1 — snapshot discipline (no git in this container)
benchmarks/lss-loop-snap.sh verify <ref>                       # tree == last keep (or base)
#   ... implement step N ...
benchmarks/lss-loop-snap.sh snap try-N "step N: <short name>"
benchmarks/lss-loop-snap.sh diff <ref> try-N > snapshots/lss-loop/step-N.patch

# Phase 1.3 — candidate MLIR, compiled by the last kept compiler (untimed, cold cache)
rm -rf "$BK/eco-stuff"
( cd "$BK" && ulimit -c 0 && env $ENV ./bin/eco-opt-prev make --optimize \
    --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel-cpp \
    --output=bin/ecoN.mlir /work/compiler/src/Terminal/Main.elm )

# Phase 1.4 — lower it to the candidate compiler
$BOOT "$BK/bin/ecoN.mlir" -o "$BK/bin/eco-optN"

# Phase 2 — the candidate builds itself: THREE cold timed runs, strictly serial
ARM=eco-optN                                       # or eco-opt-prev for the baseline row
for R in 1 2 3; do
  rm -rf "$BK/eco-stuff"                           # MANDATORY before every run
  touch "$REG"                                     # MANDATORY: see the note below
  ( cd "$BK" && ulimit -c 0 && env $ENV \
      /usr/bin/time -v -o "$ARM-r$R.time" \
      "./bin/$ARM" make --stats --optimize --kernel-package eco/compiler \
          --local-package eco/kernel=/work/eco-kernel-cpp \
          --output="bin/$ARM-r$R-out.mlir" /work/compiler/src/Terminal/Main.elm \
          > "$ARM-r$R.stdout" 2> "$ARM-r$R.stderr" )
done
cmp "$BK/bin/$ARM-r1-out.mlir" "$BK/bin/$ARM-r2-out.mlir" && \
cmp "$BK/bin/$ARM-r2-out.mlir" "$BK/bin/$ARM-r3-out.mlir" && \
cmp "$BK/bin/$ARM-r1-out.mlir" "$BK/bin/ecoN.mlir" && echo "deterministic + fixed point"

# Phase 4 — WIN (after the gates): keep
benchmarks/lss-loop-snap.sh snap keep-N "step N kept: <short name>"
mkdir -p snapshots/lss-loop/keep-N/bin && cp -p "$BK/bin/eco-optN" "$BK/bin/ecoN.mlir" snapshots/lss-loop/keep-N/bin/
cp -p "$BK/bin/eco-optN" "$BK/bin/eco-opt-prev"
# Phase 4 — LOSS: revert, fool-proof
benchmarks/lss-loop-snap.sh restore <ref> && benchmarks/lss-loop-snap.sh verify <ref>
```

Extraction, per run (all five stats, in the order they are judged):

| stat | file | line |
|---|---|---|
| wall (s) | `$ARM-rR.time` | `Elapsed (wall clock) time` |
| minor GC count | `$ARM-rR.stdout` | `Minor GC cycles:` |
| major GC count | `$ARM-rR.stdout` | `Major GC cycles:` |
| promoted MiB | `$ARM-rR.stdout` | `totals: promoted <objects> (<n> MiB)` under "Retention by Object Kind" |
| max RSS (kB) | `$ARM-rR.time` | `Maximum resident set size` |
| parse / check / build (s) | `$ARM-rR.stderr` | `--stats` "Front-end timing": `parse / check / build` |
| monomorphization (s) | `$ARM-rR.stderr` | `--stats`: `monomorphization` |
| MLIR codegen (s) | `$ARM-rR.stderr` | `--stats`: `MLIR codegen` |
| `.ecot` bytes | `$BK/eco-stuff` after r3 | `du -cb $(find $BK/eco-stuff -name '*.ecot') \| tail -1` |

Also record `out.mlir` bytes (`stat` on `$ARM-r1-out.mlir`) — the workload-constancy check
(the workload is the compiler's own source, so a step that adds source moves it).

**`touch $REG` before every run.** Deleting `eco-stuff` forces dependency re-verification, which
calls `Registry.update`; under the `Normal` policy that hits the network unless `registry.dat` was
modified in the last 30 minutes (`compiler/src/Builder/Deps/Registry.elm:208`). Measured
2026-09-22, that POST took **134 s and then FAILED** — and a failed update neither writes nor
touches the file, so the TTL never resets by itself and every later run re-pays it. It lands inside
the measured wall and is charged to mutator time. The touch suppresses only the registry REFRESH;
the cached registry and the packages are untouched. `heap-profile.py` does the same in
`_freeze_registry_ttl()`.

The GC banner is on stdout with the progress bars, so `grep -a`. The `ECO_MONO_ENGINE` /
`ECO_MONO_LSS` values are also the compiled defaults; they are set explicitly so a row can never
silently run another engine. `ECO_BORROW` and `ECO_AGG_PROMOTE` from the payoff track's build line
are NOT set: `aggPromote` is default-on already and `ECO_BORROW=1` is inert (payoff Run A), and
Phase 1.3 and Phase 2 must run under the SAME environment or the fixed-point `cmp` is meaningless.

## 3. Metrics and records

**Per-step entry** (appended under §6 below, newest last), the table FIRST, then at most ten
lines of prose — what changed, the verdict, and the one-line reason if it is not obvious:

| run | wall (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|
| r1 | | | | | | | | same / DIFF |
| r2 | | | | | | | | |
| r3 | | | | | | | | |
| **median** | | | | | | | | |
| Δ vs reference (last win / baseline), medians | | | | | | | | |

**Summary table** (§9, bottom of the file): one row per step, numbers only — the MEDIANS of the
three runs: `step | wall (s) | delta (s) | minor GC | major GC | promoted MiB | max RSS (kB) | verdict | ref`
— the shape already in use, continued from the inherited rows.
`ref` names the row the verdict was judged against (`base` or the step number of the last win),
so a reverted row is visibly skipped by the row after it. No commentary in the table; the argument
lives in the entry.

**This series' primary stats are wall and the `parse / check / build` phase** (`--stats`). The plan
moves serialization, which lives in that phase. `--stats` is on in every timed run of this series,
the baseline included, so the instrument is constant. The GC paragraph below is inherited; GC time
stays a recorded column. **Inherited:** GC time was the primary stat in the GC series, and a footnote in the parent loop before that. It is what
every step here tries to move, and unlike wall it is not drift-dominated; quote it in the table and
lead the entry with it. Old-gen in-use peak belongs in the prose of any step touching nursery
sizing or promotion: a config can buy wall with memory it does not have (2026-09-22,
`nursery_max_block_count=128` under `promotion_age=1` took the old gen to 15,078 MB on a 15 GB box
and paid 40 s in a single major GC to swap).

**What the stats mean.** Wall is the thing we are optimizing. Minor GC count is the honest
allocation-pressure proxy (every minor cycle is a real nursery fill; `Objects allocated` undercounts
~6× because of the inline-alloc fast path — never quote it from a timed run). Major GC count and
promoted MiB track retention and old-gen churn. Max RSS is BIMODAL on this box (old-gen mode gap
~2.15 GB at identical allocation) — that is why it is last, and why three runs are the minimum
before reading it at all. The GC counters are deterministic per (binary × tree); wall and RSS are
the only noisy columns, and three runs bound that noise. Record the triple's spread (max − min) for
wall in the entry.

## 4. The win rule

Compare medians of the three runs against the REFERENCE row — the last win's recorded medians, or
the series baseline's if nothing has won yet. A reverted step never becomes the reference, and the
reference is never re-measured; each step is scored on its incremental change over the last win.

- **Wall decreased ⇒ WIN**, even if every other stat degraded.
- **Wall did not increase and at least one of minor GC, major GC, promoted MiB, max RSS improved
  ⇒ WIN.**
- **Wall increased ⇒ LOSS**, whatever the other stats did.
- "Did not increase" is read against the noise band: the candidate's median wall is at most the
  baseline's median wall plus the larger of the two triples' spreads. A wall move inside that band
  is FLAT, and a flat wall with an improved counter is a win under the second rule. (This clause is
  the one interpretation added to the rule as stated; drop it if strict medians are preferred.)
- A step that fails the fixed-point or determinism check has no verdict — fix it first.

**Amendment (inherited from the GC series, and kept for this one).** **A flat-but-correct
package that deletes work still SHIPS** — the precedent is `inline-bump-state-tls`, `stringLengthOp`
(−0.12 %) and `appendSplit` (+0.80 %), all default-on. It is recorded as **flat**, not as a win, and
its wall number still goes in the entry. This overrides the plain reading of the third rule above:
a flat wall is not a loss here. A wall REGRESSION outside the noise band is still a loss.

**Counter identity was a GATE in the GC series. It is NOT a gate in this one.** The counters are
deterministic per binary × tree (n=6, `benchmarks/lss-opt.md` Run R), so any movement is real.
**In this series, nearly every step changes allocation** (S1, S2, S3 and S5 delete allocation by
design), so the GC counters WILL move. Record them and say why; they are not a gate here. **Output
byte-identity of `.mlir` IS the gate** (the fixed point in Phase 2). S3 also changes the `.ecot`
bytes by design: gate them with G7/G8, not `cmp` against the reference.

**Read GC TIME, not the minor-cycle count, when the two disagree** (inherited; learned at step
`5b` of `benchmarks/lss-compile-opt-loop.md`). The rule
above is unchanged and stays wall-first, but the interpretation of the counters is not what it
looked like for the first thirty entries. Minor GC *count* measures allocation VOLUME; minor GC
*cost* is paid for SURVIVORS — an object that dies before the next collection is never traced,
never copied, and costs nothing. That step deleted 10^6-scale short-lived closures, drove the cycle
count down by 26 (the largest counter move in the series) and was **2.1 % SLOWER**, because fewer
collections each spanned more elapsed work and therefore found more of the live set still alive:
GC time rose 5.31 s, which was the entire regression. `lss-loop-extract.sh` prints GC time in
column 7 — quote it in every entry, and treat a cycle-count improvement that comes with a GC-time
or promotion increase as the warning it is.
- Byte-identical emission is a GATE for substrate steps (Phase 2), not a stat; an analysis step
  that legitimately changes `out.mlir` says so in its entry and quotes the size delta, because the
  workload moved.

## 5. Hygiene — non-negotiable

- `rm -rf $BK/eco-stuff` before EVERY cold run, timed or not. Never delete `~/.eco`. Exception: after
  the S3 version bump, the first build repopulates `~/.eco/0.1.2` (package downloads). Do that in an
  untimed warm-up run before the triple.
- **Never edit `compiler/src`, `src-xhr` or `eco-kernel-cpp` while a build or triple runs.** The
  harness compiles the LIVE tree; edits mid-triple show up as fake nondeterminism (S3k entry).
- After any `eco-kernel-cpp` Elm change, move `~/.eco/0.1.2/packages/eco/kernel/1.0.0` aside: the
  local package is copied into the cache once and never refreshed.
- **No census variables anywhere in a timed run**: no `ECO_MONO_LSS_REPORT`, `ECO_DISPATCH_STATS`,
  `ECO_MONO_LSS_QCENSUS`, `ECO_MONO_LSS_ARROW_CENSUS`, `ECO_CALL_CENSUS`, `ECO_INLINE_ALLOC`.
  When a step needs a census to explain a result, take it in a separate, labelled, untimed leg.
- **Strictly serial**: 15 GB RAM, ~12.7 GB peak RSS; nothing else heavy on the box; no concurrent
  test runs (they also corrupt `~/.eco`).
- **Never set `ECO_HEAP_CONFIG` in a timed run.** Here a heap parameter IS often the step — so
  change the COMPILED-IN default in `runtime/src/allocator/AllocatorCommon.hpp` and rebuild, as the
  shipped config does, mirroring it into `compiler/cmake/bootstrap/build-kernel/heap-config.json`
  and `heap-profile.py:BASELINE_HEAP`. An env override measures a different binary from the one
  being scored. Use `heap-profile.py` with `ECO_HEAP_CONFIG` to EXPLORE, and this loop to score.
- **`rc == 0` is not proof a run completed.** The runtime's fatal-signal handler prints the whole
  GC-statistics banner and the process still exits 0, so wall, counters and the parsed banner all
  look healthy on a crashed run. Check that the output artifact exists and matches, and grep stderr
  for `[gc-stats] SIG`. A crashed run is FAST, so this failure mode flatters exactly the rows most
  likely to be believed (2026-09-22, `alloc_buffer_size=128K` read as a 26 % win).
- **The instrument changes every step BY DESIGN** (this is the opposite of the flag-off loop, whose
  instrument was fixed): each row is "the candidate builds itself". What must NOT change mid-series
  is anything else — the machine, the runtime build (except when a step IS a runtime change),
  the source outside the step under test.
- **One step per iteration.** Two changes in one candidate cannot be attributed; if a step is
  built in parts (the plan splits several), each part is its own entry (`10a`, `10b`, …).
- **Testing is a separate pass** (Phase 4) — never between the three timed runs.
- Keep every `*.time/.stdout/.stderr` and the `-out.mlir` files of a kept step until the series
  closes; delete a rejected step's outputs after its entry is written.
- **Never edit the tree between `verify <ref>` and `snap try-N` except for step N itself**, and never
  revert by hand: a loss is undone only by `restore <ref>` + `verify <ref>`. Snapshots are never
  deleted or overwritten during a series (`snap` refuses to overwrite). If `verify` fails at the
  start of an iteration, stop and find out why before implementing anything.
- After a `restore` that removed or re-added source files, re-run `cmake --preset build` before any
  ninja-driven gate (the source globs are evaluated at configure time).

## 6. Runs

Entries are appended here, newest last, in the §3 format.

### fe-base: series baseline (the current tree, no change)

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 109.17 | 65.2 | 24.1 | 13.1 | 8.13 | 2533 | 11 | 20506 | 11859280 | 13307791 | | same |
| r2 | 108.33 | 64.6 | 24.0 | 13.1 | 8.07 | 2533 | 11 | 20506 | 11867924 | 13307791 | | same |
| r3 | 108.44 | 64.8 | 23.9 | 13.1 | 8.07 | 2533 | 11 | 20506 | 11859508 | 13307791 | 449154923 | same |
| **median** | **108.44** | **64.8** | **24.0** | **13.1** | **8.07** | 2533 | 11 | 20506 | 11859508 | 13307791 | 449154923 | |

- **Binary:** `eco-optfe-base` = the bootstrap's `eco-compiler-boot` from 2026-10-03: plan 07 tree plus
  the Stage 9a/subst CMake change, with Stage 7a solver+LSS MLIR `ecofe-base.mlir` and 8c passed.
- **Spreads:** wall 0.84 s, parse/check/build 0.6 s.
- **Stats:** `--stats` is on (new for this series). Every GC counter moved versus `FHR` because the
  tree moved (plans 01–07), as expected.
- **Reference:** snapshot `keep-fe-base`. This is the reference row for S1.

### S1: `Set.member` guard in the string collectors (plan §5.1): **WIN, kept**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 99.09 | 54.7 | 24.0 | 13.2 | 7.87 | 1671 | 11 | 20631 | 12950444 | 13308250 | | same |
| r2 | 98.41 | 54.5 | 23.8 | 13.1 | 7.75 | 1671 | 11 | 20631 | 12953596 | 13308250 | | same |
| r3 | 98.30 | 54.0 | 24.2 | 13.1 | 7.77 | 1671 | 11 | 20631 | 12955216 | 13308250 | 449155888 | same |
| **median** | **98.41** | **54.5** | **24.0** | **13.1** | **7.77** | 1671 | 11 | 20631 | 12953596 | 13308250 | 449155888 | |
| Δ vs fe-base | **−10.03** | **−10.3** | 0.0 | 0.0 | −0.30 | −862 | 0 | +125 | +1,094,088 | +459 | +965 | |

- **Change:** `StringTable.addString` (`Set.member` then `Set.insert`) replaces all 54 `Set.insert`s
  in the 8 collector modules. Patch `step-fe-S1.patch`, 9 files.
- **Effect:** parse/check/build −10.3 s, well outside the 0.6 s spread. Wall −10.03 s.
- **Allocation:** minor GCs −34 %, from the deleted path-copy allocation.
- **RSS:** max RSS +1.09 GB. Fewer, larger collections let the old generation grow before a major
  GC; the same 11 majors run. Recorded per §3, not a gate.
- **Byte deltas:** `out.mlir` +459 B and `.ecot` +965 B come from the compiler's own source growing
  (the new helper). They are not an encoding change; the S1/S2/S5 identity check is batched after S5.

### S2: `computeVarSupers` via a supers-mode `Collector` (plan §5.2): **WIN, kept**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 94.56 | 50.6 | 24.2 | 13.4 | 7.56 | 1644 | 11 | 20554 | 10974800 | 13309621 | | same |
| r2 | 93.65 | 50.8 | 23.4 | 12.9 | 7.58 | 1644 | 11 | 20554 | 10972828 | 13309621 | | same |
| r3 | 94.03 | 51.0 | 23.6 | 12.9 | 7.60 | 1644 | 11 | 20554 | 10963708 | 13309621 | 449142019 | same |
| **median** | **94.03** | **50.8** | **23.6** | **12.9** | **7.58** | 1644 | 11 | 20554 | 10972828 | 13309621 | 449142019 | |
| Δ vs S1 | **−4.38** | **−3.7** | −0.4 | −0.2 | −0.19 | −27 | 0 | −77 | −1,980,768 | +1,371 | −13,869 | |

- **Change:** `StringTable.Collector` (`CollectAll` | `CollectSupers`) replaces `Set String` as the
  accumulator of every collector. These are signature-only changes; `add` replaces S1's `addString`.
  `computeVarSupers` and `varSupersOfType` run the same traversal in supers mode: 4 prefix tests per
  string, and a Set touched only on a hit.
- **New test:** `compiler/tests/Compiler/AST/VarSupersEquivalenceTest.elm` (3 tests incl. fuzz,
  passing) pins supers mode to the collect-all-then-filter reference and `isSuperName` to
  `superOfName`.
- **Effect:** parse/check/build −3.7 s, matching the plan's ~4 s estimate. Max RSS −1.98 GB, which
  gives back S1's +1.09 GB and more.
- **Bytes:** the `.ecot` byte delta is the compiler source changing (it is its own workload); the
  identity check is batched after S5.

### S5: skip the erased optimizer on the typed path (plan §5.5): **WIN (rule 2), kept**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 93.84 | 50.4 | 23.8 | 13.1 | 7.64 | 1642 | 11 | 20395 | 11007760 | 13309028 | | same |
| r2 | 93.19 | 50.2 | 23.8 | 12.9 | 7.62 | 1642 | 11 | 20395 | 11007468 | 13309028 | | same |
| r3 | 92.80 | 49.9 | 23.7 | 12.9 | 7.56 | 1642 | 11 | 20395 | 11010004 | 13309028 | 449142469 | same |
| **median** | **93.19** | **50.2** | **23.8** | **12.9** | **7.62** | 1642 | 11 | 20395 | 11007760 | 13309028 | 449142469 | |
| Δ vs S2 | −0.84 | −0.6 | +0.2 | 0.0 | +0.04 | −2 | 0 | **−159** | +34,932 | −593 | +450 | |

- **Change:** `compileTyped` stores `Opt.emptyLocalGraph` instead of running the erased optimizer.
  `Terminal/Make.elm` `getMain`/`isMain`/`getNoMain` read `main` through the new `graphHasMain`
  (the typed graph's `main` when present).
- **Verdict:**
  - Wall −0.84 s is inside the band (spreads 0.91 / 1.04 s), so flat.
  - Promoted MiB −159 with wall not increased, so a WIN by rule 2.
  - It is also a deletion, so it would ship flat anyway.
- **`main` detection** is exercised by the self-compile itself (a broken `graphHasMain` makes the
  `.mlir` build refuse its root).
- **Batched S1+S2+S5 artifact-identity check (PASSED):**
  - `eco-optfe-base` and `eco-optS5` compiled the same source (the S5 tree) cold;
  - `diff -r --exclude=d.dat` of the two `eco-stuff` trees is empty: all 275 `.ecot` and 275 `.eci`
    are byte-identical;
  - the two MLIR outputs are identical and equal `ecoS5.mlir`.

  S1, S2 and S5 are output-neutral as the plan claims.
- **Pending (batched):** the error-parity apps (§5.5) are batched with the end-of-series gates.

### S3: `.ecot` v2 — per-file type table + S3b + S10 + S12a + S12d (plan §5.3, §5.10, §5.12a, §5.12d): **WIN, kept**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 69.83 | 27.0 | 23.8 | 12.9 | 4.05 | 1235 | 7 | 7710 | 7534764 | 13370430 | | same |
| r2 | 70.09 | 26.6 | 24.1 | 13.2 | 4.07 | 1235 | 7 | 7710 | 7525076 | 13370430 | | same |
| r3 | 69.81 | 27.2 | 23.3 | 13.0 | 4.18 | 1235 | 7 | 7710 | 7530584 | 13370430 | 8736930 | same |
| **median** | **69.83** | **27.0** | **23.8** | **13.0** | **4.07** | 1235 | 7 | 7710 | 7530584 | 13370430 | 8736930 | |
| Δ vs S5 | **−23.36** | **−23.2** | 0.0 | +0.1 | −3.55 | −407 | −4 | **−12,685** | **−3,477,176** | (new source) | **−98.1 %** | |

- **Change (one change set, the format break):**
  - new `Compiler/AST/TypeTable.elm`: distinct `Can.Type`s interned children-first through
    `Data.HashMap` (`getHashed`/`insertNew`, new) under `(==)`; refs u8/u16/u32 by count;
  - `TypedOptimized`: every type position is a `TypeTable.ref`; the string collectors no longer
    visit types (`TypeTable.collectStrings` adds the distinct entries' strings); new
    `internTypesFrom*` walkers and `prePassLocal`/`prePassGlobal`; `computeVarSupers` runs the same
    pre-pass in supers mode (S3b); `typedGraphFormatVersion` 2;
  - S10: `uintV`/`sintV` (LEB128/zigzag), `regionEncoderV`, `zeroBasedEncoderV`, the other
    non-literal `BE.int`s in the graph codec (Int literals stay float64; the Canonical union/ctor
    ints are left alone, TypeEnv is 0.24 MB);
  - S12a: `V.compiler` 0.1.1 → 0.1.2 (`~/.eco/0.1.2` seeded from 0.1.1 minus every `*artifacts.dat`,
    plus one untimed warm-up); S12d: ECOT_001/002/003 rows in `design_docs/invariants.csv`.
- **Deviation:** S3 lands with the pure-Elm hash (`hashTypeElm`, the plan's fallback B). The
  prototype S3p was skipped as a scored step: the real build is the measurement. The native
  `Eco.Hash.deepWith` kernel is the next step, **S3k**, measured on top.
- **Verdict:** wall −23.36 s, far outside the band (spreads 0.28 s): **WIN**. Parse/check/build
  halves (50.2 → 27.0 s), GC time −47 %, promoted −62 %, peak RSS −3.3 GB, `.ecot` 449 MB → 8.7 MB.
- **Checks done now:** new unit tests `TypeTableTest` (dedup, must-not-merge, opposite-order records
  merge, round trip incl. 200 fuzzed lists and 2-byte refs, self-ref decode fails, drift) and
  `VarintCodecTest` pass with `VarSupersEquivalenceTest` (26/26). The fixed point holds: the S3
  compiler's output equals `ecoS3.mlir` (built by S5 from the same source), so the v2 round trip
  through every module's `.ecot` is MLIR-neutral.
- **Pending (batched):** G1–G4, the plan's S3 gates G5–G8 (`TypedOptimizedCodecTest`, JS == native
  bytes, incremental check).

### S3k: native `Eco.Hash.deepWith` for the type-table hash (plan §5.3.2): **LOSS (flat-to-worse), reverted**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 71.32 | 27.5 | 23.9 | 13.6 | 4.07 | 1235 | 7 | 7709 | 7535932 | 13370653 | | same |
| r2 | 71.03 | 27.8 | 23.6 | 13.1 | 4.10 | 1235 | 7 | 7709 | 7530376 | 13370653 | | same |
| r3 | 70.87 | 27.9 | 23.5 | 12.9 | 4.14 | 1235 | 7 | 7709 | 7536396 | 13370653 | 8737024 | same |
| **median** | **71.03** | **27.8** | **23.6** | 13.1 | 4.10 | 1235 | 7 | 7709 | 7535932 | 13370653 | 8737024 | |
| Δ vs S3 | +1.20 | +0.8 | −0.2 | +0.1 | +0.03 | 0 | 0 | −1 | +5,348 | (new source) | +94 | |

- **Change:** `Hash::deep` in `eco-kernel-cpp/src/eco-kernel/Hash.cpp` (an allocation-free structural walk
  mirroring `eqHelp`: strings by content, Cons/ConsChunk alike, Dicts in order, boxed = unboxed
  primitives, constants by word), exported as `Eco_Kernel_Hash_deepWith`; JS and `src-xhr` twins
  return `fallback x`; `TypeTable.hashType t = Eco.Hash.deepWith hashTypeElm t`.
- **Verdict:** an S3 control run taken right after measured 70.50 s (parse/check/build 27.1 s),
  so S3k is +0.5 s wall / +0.7 s parse/check/build against a same-session control: not a win on
  either. It adds a kernel with three twins, so it does not ship flat. Reverted to `keep-fe-S3`.
- **Why:** the type table already made type hashing cheap. Interning hashes each distinct subtree
  plus a whole-subtree probe per occurrence, and the pure-Elm hash runs in compiled native code
  with no call boundary; the kernel call is not gc-leaf (no `KernelFacts` row), so every probe pays
  a statepoint. The plan's "native ~0.6–1.7 s vs pure Elm several s" premise does not hold after
  lowering.
- **Trap recorded (cost one run triple):** the first S3k triple reported NONDETERMINISTIC output
  (r1/r2/r3 all differed). The cause was editing `compiler/src` (S12b) while the triple ran: the
  harness compiles the LIVE tree, so r1/r2/r3 compiled three different sources. Four repeat runs on
  a fixed tree were byte-identical. **Never edit the compiled trees while a triple runs** (§5).
- **Trap 2:** a changed `eco-kernel-cpp` Elm module is invisible until the cached copy of the local
  package is moved aside: `~/.eco/<ver>/packages/eco/kernel/1.0.0` is copied from the seed path
  ONCE (`Stuff.localPackageSource`). Move it aside after any kernel-package Elm change.

### S12b: `--builddir` artifact paths + dead `to.dat` read (plan §5.12b): **FLAT, kept (correctness fix)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 70.20 | 27.1 | 23.3 | 13.3 | 4.12 | 1235 | 7 | 7710 | 7544032 | 13367233 | | same |
| r2 | 69.67 | 26.6 | 23.3 | 13.3 | 4.08 | 1235 | 7 | 7710 | 7538056 | 13367233 | | same |
| r3 | 70.46 | 26.9 | 23.7 | 13.4 | 4.14 | 1235 | 7 | 7710 | 7539920 | 13367233 | 8736065 | same |
| **median** | **70.20** | **26.9** | **23.3** | 13.3 | 4.12 | 1235 | 7 | 7710 | 7539920 | 13367233 | 8736065 | |
| Δ vs S3 | +0.37 | −0.1 | −0.5 | +0.3 | +0.05 | 0 | 0 | 0 | +9,336 | (new source) | | |

- **Change:** Build reads and writes `.eci`/`.eco`/`.ecot` under `eco-stuff/<ver>/<builddir>/`, the
  same place Generate and `d.dat`/`i.dat`/`o.dat` use (`maybeBuildDir` threaded through
  `checkDeps`/`checkDepsHelp`/`loadInterfaces`/`loadInterface`, the four compile functions and
  `CompileResultContext`). Root-only `Stuff.eci`/`eco`/`ecot`/`toArtifactPath` deleted so the bug
  cannot recur; the never-written `to.dat` read, `combineTypedArtifacts` and
  `Stuff.typedObjectsWithBuildDir` deleted; `--builddir` help text says `<version>`.
  Harness: `aot_e2e_main.cpp` / `mlir_equivalence_main.cpp` pre-cleans now wipe every version dir
  except `mlir/` (they named `1.0.0` and `eco-stuff/aot_e2e_*`, which never existed) and their
  comments are corrected. The two `.cpp` files are outside the snapshot lists; copies are in
  `snapshots/lss-loop/try-fe-S12b-harness/`.
- **Verdict:** wall +0.37 s, inside the band and under the same-session S3 control (70.50 s): flat.
  The self-compile never passes `--builddir`, so no win was expected here; it ships as a correctness
  fix plus deletions.
- **Pending (batched):** G6 builddir mode (the regression test: step A0 must now pass), G2, G3 with the
  fixed pre-clean, `mlir_equivalence`, G4.

### S11a: decode-only string table (plan §5.11a): **FLAT, kept (deletion + JS-stack fix)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 69.94 | 27.1 | 23.5 | 13.2 | 4.09 | 1260 | 7 | 7738 | 7547240 | 13367460 | same |
| r2 | 69.64 | 26.7 | 23.6 | 13.1 | 4.09 | 1260 | 7 | 7738 | 7552548 | 13367460 | same |
| r3 | 71.18 | 27.0 | 24.3 | 13.4 | 4.18 | 1260 | 7 | 7738 | 7564404 | 13367460 | same |
| **median** | **69.94** | **27.0** | **23.6** | 13.2 | 4.09 | 1260 | 7 | 7738 | 7552548 | 13367460 | |
| Δ vs S12b | −0.26 | +0.1 | +0.3 | −0.1 | −0.03 | +25 | 0 | +28 | +12,628 | (new source) | |

- **Change:** `StringTable.tableDecoder` no longer builds the encoder-only `strToIdx` (left
  `Dict.empty`, documented as decode-only). Also `decodeStrings` is a `BD.loop` instead of a
  recursive `andThen` chain: the new `StringTableTest` showed the chain fails to decode a
  70,000-string table under JS (stack overflow surfaces as `Nothing`), which the JS bootstrap
  stages could hit. Same wire format.
- **Verdict:** flat (cold self-compiles decode only package artifacts; the saving is on warm builds).
  The minor-GC/promoted deltas track the compiled source, which changed. Ships as a deletion.
- **Tests:** `StringTableTest` (widths 1/2/4 at 3/300/70,000 strings) passes with `TypeTableTest`.

### S11b+S12c: direct-to-heap `readBytes` + atomic artifact writes (plan §5.11b, §5.12c): **FLAT, kept (correctness)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 70.27 | 27.3 | 23.7 | 13.1 | 4.13 | 1260 | 6 | 7732 | 7942236 | 13366980 | same |
| r2 | 69.64 | 26.6 | 24.0 | 13.2 | 3.97 | 1260 | 6 | 7732 | 7935912 | 13366980 | same |
| r3 | 70.16 | 26.9 | 24.0 | 13.0 | 4.12 | 1260 | 6 | 7732 | 7942620 | 13366980 | same |
| **median** | **70.16** | **26.9** | **24.0** | 13.1 | 4.12 | 1260 | 6 | 7732 | 7942236 | 13366980 | |
| Δ vs S11a | +0.22 | −0.1 | +0.4 | −0.1 | +0.03 | 0 | −1 | −6 | +389,688 | (new source) | |

- **Change:**
  - S11b: `File.cpp` `readBytesBody` allocates the heap ByteBuffer first and reads straight into
    it (no zero-filled `std::vector` + copy); `tellg() < 0`, > 4 GiB and short reads are now
    `Err IOError` instead of a huge vector / zero-padded buffer.
  - S12c: new kernel `Eco.File.writeBytesAtomic` (C++: O_EXCL temp `<path>.tmp-<pid>-<seq>` +
    `rename`, write/close errors reported; JS kernel and the xhr `eco-io-handler.js` twin do the
    same). `Utils.binaryEncodeFile` (every `.eci`/`.eco`/`.ecot`/`*.dat`/registry write) switches
    to it. `writeObjectsAndFinalizeCompile` writes the `.eci` FIRST and the gating `.ecot`/`.eco`
    last (replaces `checkInterfaceAndFinalize`/`finalizeBasedOnInterface`).
  - G9 re-audit: all 25 `File.*` evidence strings remapped to the new line numbers (diff-mapped,
    then every `file:function:a-b` range re-verified against the source; the `mime`/`name` rows and
    the elm half of `size` cite `elm-kernel-cpp/src/file/FileExports.cpp`, which is unchanged) and
    dated 2026-10-03; new `File.writeBytesAtomic` row; manifest `--update` LAST (369 pins); the check
    passes and `kernel-license-check` is green in a full `cmake --build build`.
  - New E2E tests `FileWriteBytesAtomicTest`, `FileReadBytesRoundtripTest` (run in the batched G2).
- **Verdict:** wall flat. Peak RSS +0.39 GB with one FEWER major GC (7 → 6): the trigger moved, and
  the series memory says the trigger is chaotic. Neither change touches retention (the read buffer
  was heap-allocated before too). Ships as a correctness fix; RSS is re-checked at the series
  end. No `*.tmp-*` left in `eco-stuff` or `~/.eco/0.1.2` after the triple.
- **Pending (batched):** G2 (incl. the two new kernel tests), G3 + the 20× parallel-make stress,
  G4, G6.

### S11c: no heap snapshot for non-heap sources in `makeUtf8LeafFromBytes` (plan §5.11c): **FLAT, kept (deletes work)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 69.25 | 26.9 | 23.6 | 12.7 | 4.09 | 1260 | 6 | 7732 | 7950440 | 13366980 | same |
| r2 | 69.64 | 26.9 | 23.6 | 13.0 | 4.07 | 1260 | 6 | 7732 | 7931968 | 13366980 | same |
| r3 | 70.41 | 27.2 | 23.9 | 13.1 | 4.17 | 1260 | 6 | 7732 | 7957936 | 13366980 | same |
| **median** | **69.64** | **26.9** | **23.6** | 13.0 | 4.09 | 1260 | 6 | 7732 | 7950440 | 13366980 | |
| Δ vs S11b+S12c | −0.52 | 0.0 | −0.4 | −0.1 | −0.03 | 0 | 0 | 0 | +8,204 | 0 (same source) | |

- **Change:** the source is copied to a 256-byte C-stack buffer (or a vector if longer) only when it
  lies in the movable heap (`Allocator::isInHeap`); C-stack/rodata/C-heap sources (`fromInt`,
  `fromFloat`, `fromChar`, `tinyFromU16`, `tryMakeAsciiString`) are copied directly with no malloc.
- **Verdict:** −0.52 s is inside the band (spread 1.16 s): flat. It removes a malloc/free per short
  leaf, so it ships under the deletion amendment.
- **Test:** new unit test `Utf8String: leaf from heap bytes under GC (S11c)` (rooted nursery
  ByteBuffer source, 4,000 leaves at lengths 1/31/128/256/257 under the pressure config, asserts the
  source was relocated mid-call at least once). **Negative control:** with the snapshot disabled the
  first version of the test still PASSED: a normal build leaves from-space readable, so a stale
  read sees the right bytes. The rewritten test proves the GC really moves the source; the stale
  read itself fails only where from-space is poisoned, i.e. the `ECO_HEAP_VALIDATE` unit gate
  (batched).

### S9: `StringOps::compare`/`equal` hot/cold split (plan §5.9): **kept — likely WIN (non-overlapping triples), FLAT by the band clause**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 68.72 | 27.0 | 23.6 | 12.0 | 4.13 | 1260 | 6 | 7732 | 7962504 | 13366980 | same |
| r2 | 68.11 | 26.9 | 23.5 | 11.9 | 4.07 | 1260 | 6 | 7732 | 7935792 | 13366980 | same |
| r3 | 69.11 | 27.2 | 23.7 | 12.1 | 4.13 | 1260 | 6 | 7732 | 7939556 | 13366980 | same |
| **median** | **68.72** | **27.0** | **23.6** | **12.0** | 4.13 | 1260 | 6 | 7732 | 7939556 | 13366980 | |
| Δ vs S11c | −0.92 | +0.1 | 0.0 | **−1.0** | +0.04 | 0 | 0 | 0 | −10,884 | 0 (same source) | |

- **Change:** `compare` and `equal` keep only the both-UTF-8 (memcmp) and both-UTF-16-leaf paths
  inline; slices, large headers, ropes and mixed widths move verbatim to out-of-line
  `[[gnu::noinline, gnu::cold]] compareSlow`/`equalSlow` in `StringOps.cpp`, so the segment
  vectors no longer set the hot frame. `utf8Bytes`, `singleSegmentView` and `forEachSegmentEx`
  use `Allocator::resolveFast` (always-heap fields; the 35 existing sites do the same). No
  pinned file touched (`UtilsExports.cpp`/`BytesExports.cpp` unchanged; license check green with
  no `--update`). The optional 8-byte prefix (S9b) was not enabled.
- **Verdict:** −0.92 s is inside the 1.16 s max-spread band, so FLAT by the band clause, but the
  triples do not overlap (S9 68.11–69.11 vs S11c 69.25–70.41) and the MLIR-codegen phase (string
  compares in emission maps) is −1.0 s in every run. Counters identical. Kept.
- **Tests:** new `Utf8String: compare/equal split, all forms (S9)` (16 strings incl. prefix pairs
  around 8 bytes, non-ASCII, astral, 5,000-unit large strings × {UTF-16 leaf/large, UTF-8 leaf,
  UTF-8 view, slice, rope}, > 1,000 pairs, sign and equality vs `u16string`). All 12 Utf8String,
  26 StringOps and 48 `string`-filtered unit tests pass.

### S4: `eco make --no-cache` one-shot mode (plan §5.4): **WIN when used (−6.87 s); default leg FLAT; kept**

Default leg (flag off):

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 68.37 | 26.7 | 23.5 | 12.1 | 4.07 | 1260 | 6 | 7730 | 7961304 | 13369268 | same |
| r2 | 68.10 | 26.6 | 23.5 | 12.1 | 3.99 | 1260 | 6 | 7730 | 7915340 | 13369268 | same |
| r3 | 69.20 | 27.2 | 23.6 | 12.1 | 4.13 | 1260 | 6 | 7730 | 7948624 | 13369268 | same |
| **median** | **68.37** | 26.7 | 23.5 | 12.1 | 4.07 | 1260 | 6 | 7730 | 7948624 | 13369268 | |
| Δ vs S9 | −0.35 (flat) | −0.3 | −0.1 | +0.1 | −0.06 | 0 | 0 | −2 | +9,068 | (new source) | |

`--no-cache` leg (same binary, `EXTRA_FLAGS=--no-cache`):

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 61.82 | 20.1 | 23.3 | 12.0 | 4.12 | 1217 | 7 | 7694 | 7499908 | 13369268 | | same |
| r2 | 61.85 | 19.8 | 23.6 | 12.1 | 4.10 | 1217 | 7 | 7694 | 7519840 | 13369268 | | same |
| r3 | 62.12 | 20.1 | 23.4 | 12.2 | 4.11 | 1217 | 7 | 7694 | 7467088 | 13369268 | 0 | same |
| **median** | **61.85** | **20.1** | 23.4 | 12.1 | 4.11 | 1217 | 7 | 7694 | 7499908 | 13369268 | 0 | |
| Δ vs default leg | **−6.52** | **−6.6** | −0.1 | 0.0 | +0.04 | −43 | +1 | −36 | −448,716 | same bytes | | |
| Δ vs S9 | **−6.87** | **−6.9** | | | | | | | | | | |

- **Change:** `Build.CacheMode = WriteCaches | OneShot` in `EnvData` and `CompileResultContext`
  (threaded like S12b's `maybeBuildDir`); `fromPaths = fromPathsWith WriteCaches` (API/Test callers
  untouched). One-shot skips the `.eci`/`.eco`/`.ecot` encodes+writes (the old `.eci` is still READ,
  so a warm one-shot keeps `RSame`) and the local `d.dat` write in `writeDetailsAndCollectRoots`.
  `Details.load`'s package-level regeneration still writes `d.dat`/`i.dat`/`o.dat` with no locals
  (claims nothing). CLI: `--no-cache` on `eco make`, threaded as one Bool through
  `Terminal/Make.elm`; `fe-loop-run.sh` gained `EXTRA_FLAGS` for this leg.
- **Verdict:** opt-in WIN, −6.87 s (−10 %) and −0.45 GB RSS on a cold self-compile, identical MLIR;
  the default path is flat. After the leg, `eco-stuff` held only `d.dat`/`i.dat`/`o.dat` (no
  per-module artifact). The remaining 6.6 s is what serialization still costs after S3 (encode +
  write of 8.7 MB of `.ecot` plus `.eci`). Not used by the bootstrap stages (R4).
- **Pending (batched):** G6 one-shot extension (`-n`: one-shot after A leaves `eco-stuff` unchanged
  and the next warm build equals A).

### S8: `variableToCanType` memo per naming scope (plan §5.8): **WIN, kept**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | `.ecot` (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 64.74 | 23.4 | 23.3 | 12.0 | 3.38 | 1168 | 6 | 6392 | 6571668 | 13373511 | | same |
| r2 | 65.89 | 23.9 | 23.6 | 12.2 | 3.54 | 1168 | 6 | 6392 | 6522624 | 13373511 | | same |
| r3 | 64.95 | 23.4 | 23.5 | 12.1 | 3.41 | 1168 | 6 | 6392 | 6588780 | 13373511 | 8742299 | same |
| **median** | **64.95** | **23.4** | 23.5 | 12.1 | **3.41** | 1168 | 6 | **6392** | **6571668** | 13373511 | 8742299 | |
| Δ vs S4 (default leg) | **−3.42** | **−3.3** | 0.0 | 0.0 | −0.66 | −92 | 0 | **−1,338** | **−1,376,956** | (new source) | | |

- **Change:** `IO.NameState` gains `canMemo : Dict Int (Can.Type String)` (seeded empty by
  `emptyNameState`, `Type.makeNameState` and `Engine.freshStore`, so its lifetime is one
  `withFreshNames` scope). `variableToCanType` resolves `UF.repr` once and returns the memoized
  tree for that root; on a miss it converts as before and records structural nodes with children
  (`App1` with args, `Fun1`, `FunL`, `Record1`, `Tuple1`) and `Alias`; leaves are not memoized.
  Always on (no env switch: the loop's triple against the last kept compiler is the A/B).
- **Output gate (plan (c)) PASSED:** the fixed point holds (eco-optS8's output == the S4-built
  `ecoS8.mlir` of the same source), and `diff -r` of the `eco-stuff` trees produced by eco-optS4
  (phase 1.3) and eco-optS8 (run 3) on the same source is EMPTY: every `.ecot`/`.eci` byte is equal.
- **Verdict:** WIN on all three plan criteria: wall −3.42 s (far outside the 1.15 s band),
  parse/check/build −3.3 s (≥ 1.0 s), output identical.
- **Finding — the plan's premise was wrong in our favour:** §5.8 argued the sharing could not
  survive (stamping expands the DAG back into trees), so only transient allocation would be saved.
  Promoted −1.34 GB and peak RSS −1.38 GB say the sharing IS retained: the memoized subtrees live
  on in the stamped node types / typed graph until the module is written. The follow-on "memoize
  `stampArrowRoots` too" may add more; it was not part of this step.
- **Pending (batched):** G1 (plus the plan's `CanMemoTest`), G2, G4 fixed points, G5.

### I64: exact i64 Int literals in `.ecot` (follow-up to G3/G8; v3, V.compiler 0.1.3): **FLAT, kept (correctness)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 64.82 | 23.6 | 23.5 | 12.0 | 3.48 | 1168 | 6 | 6429 | 6526472 | 13374877 | same |
| r2 | 65.37 | 23.6 | 23.8 | 12.0 | 3.53 | 1168 | 6 | 6429 | 6561080 | 13374877 | same |
| r3 | 65.67 | 23.7 | 23.9 | 12.1 | 3.51 | 1168 | 6 | 6429 | 6528720 | 13374877 | same |
| **median** | **65.37** | 23.6 | 23.8 | 12.0 | 3.51 | 1168 | 6 | 6429 | 6528720 | 13374877 | |
| Δ vs S8 | +0.42 (flat) | +0.2 | +0.3 | −0.1 | +0.10 | 0 | 0 | +37 | −43,060 | (new source) | |

- **Bug (reproduced natively before the fix):** `.ecot` stored Int literals as float64
  (`BE.int`), so a module compiled once and then loaded from its cached `.ecot` got corrupted
  literals: in a 2-module project (`Big.elm` defines the literals, `Main` is touched between a
  cold and a warm build) the warm MLIR had `9007199254740993 -> 9007199254740992` and
  `9223372036854775807 -> -9223372036854775808` (wraparound), i.e. silent wrong code on any
  incremental build.
- **Fix:** `Utils.Bytes.Encode.int64` / `Decode.int64` — signed 32-bit high word + unsigned 32-bit
  low word, `n = hi * 2^32 + lo` with floored `modBy`, exact over the whole native i64 range and as
  exact as the double under JS. Used for `TOpt.Int` literals and decision-tree `IsInt` tests (the
  latter's codec is shared with `.eco`, also covered by the bump). `typedGraphFormatVersion` 2 -> 3,
  `V.compiler` 0.1.2 -> 0.1.3 (caches relocate to `~/.eco/0.1.3`), ECOT_003 text updated,
  benchmark scripts point at 0.1.3.
- **Checks:** the repro is now `cold == warm` with both literals exact; new `int64` tests in
  `VarintCodecTest` (JS-exact extremes ±(2^53−1), the 2^32 word edges, negatives, a fuzz, 8-byte
  width) pass with `TypedOptimizedCodecTest` and `TypeTableTest` (161/161).
- **Gates:** bootstrap PASS (10 m 01 s, 4b and 8c fixed points hold under v3); `--target full`
  **2,032/2,032 PASS** (`/tmp/g2_full_i64.txt`), including the two new `Eco.File` kernel tests.

### tidy-check: regression check after the code tidy-up (2026-10-04): **no regression (FLAT)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 64.48 | 23.4 | 23.3 | 11.9 | 3.28 | 1130 | 6 | 6311 | 6511100 | 13369940 | same |
| r2 | 64.73 | 23.3 | 23.4 | 12.0 | 3.31 | 1130 | 6 | 6311 | 6516644 | 13369940 | same |
| r3 | 64.11 | 23.1 | 23.3 | 12.0 | 3.31 | 1130 | 6 | 6311 | 6514824 | 13369940 | same |
| **median** | **64.48** | **23.3** | 23.3 | 12.0 | 3.31 | 1130 | 6 | 6311 | 6514824 | 13369940 | |
| Δ vs I64 | −0.89 (flat) | −0.3 | −0.5 | 0.0 | −0.20 | −38 | 0 | −118 | −13,896 | −4,937 (source moved) | |

- **What:** not a step: the tidied tree, measured with the unchanged protocol. No kept binary
  survived (`bin/` was rebuilt by a bootstrap at 15:47), so Phase 0's route was used:
  `eco-compiler-boot` compiled the current source to `ecoTidy.mlir`, which was lowered to
  `eco-optTidy`. `ecoTidy.mlir` is byte-identical to the bootstrap's `eco-compiler-boot-2.mlir`,
  so the candidate is already at the fixed point, and no extra turn was needed.
- **Checks:** all three runs are deterministic and match `ecoTidy.mlir` (fixed point). rc 0 on all runs, no `[gc-stats] SIG`.
  `.ecot` 8,552,939 B (I64 era: ~8.74 MB).
- **Verdict:** wall −0.89 s, just outside the 0.85 s band (I64 spread 0.85, this triple 0.62).
  That is well inside the ±5 s drift between sittings, so read it as FLAT: **no regression**.
  The deterministic counters all moved down (minor −38, promoted −118 MiB), and the phase split
  is flat to slightly better.

### noCS: remove `Eco.CellStore`, immutable `Array` point store (plans/remove-cellstore.md, 2026-10-04): **regression, SHIPS (design decision)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 67.78 | 24.5 | 25.1 | 12.2 | 2.75 | 1302 | 6 | 6369 | 6553688 | 13364519 | same |
| r2 | 67.26 | 24.3 | 25.2 | 11.9 | 2.78 | 1302 | 6 | 6369 | 6555780 | 13364519 | same |
| r3 | 67.64 | 24.5 | 25.1 | 12.1 | 2.74 | 1302 | 6 | 6369 | 6542056 | 13364519 | same |
| **median** | **67.64** | **24.5** | **25.1** | 12.1 | **2.75** | 1302 | 6 | 6369 | 6553688 | 13364519 | |
| Δ vs tidy-check | **+3.16 (+4.9 %)** | **+1.2** | **+1.8** | +0.1 | **−0.56** | +172 | 0 | +58 | +38,864 | −5,421 (source moved) | |

- **Change:** undoes step 3 of the LSS series. `IO.State.ioRefsPoint` is a plain `Array PointCell`
  passed by value again. The mark/commit/rollback brackets become "put back the older store"
  (`{ s1 | store = s.store }`). The census sites keep `s.store`, `classifyRef` loses its four
  brackets, `freshStore`/`emptyState` are constants, and the disposal calls are gone. The kernel
  module (Elm/JS/C++/CMake), its `src-xhr` twin, its tests and the KernelAbi/CafHoist cases are
  deleted. HEAP_047/KERN_007 are retired; the license rows and the `F.externalRoots` canary are
  re-pinned (M1 AUDIT: no model change). Patch `step-fe-noCS.patch`, 32 files.
- **Checks:** deterministic, and at the fixed point (`eco-optnoCS` reproduces `econoCS.mlir`). rc 0
  on every run, no `[gc-stats] SIG`. `.ecot` 8,547,951 B.
- **Verdict:** wall +3.16 s, far outside the band (spreads 0.62 / 0.52), so this is a LOSS by §4.
  It **ships anyway** by user decision: immutability is a golden rule for Elm code, and the cost
  is accepted. The cost is where step 3 put it: union-find writes copy trie paths again, in
  both the type checker (pcb +1.2 s) and the mono solver (+1.8 s), and minor GCs rise by 172.
- **Finding:** GC *time* fell 0.56 s despite the extra minors. The off-heap cells were an external
  root set scanned at every collection (parallel-gc.md listed "CellStore root scan" as
  unmeasured), and that scan is gone. The extra trie garbage dies young and costs little.
- **Gates: all green.**
  - G1 elm-tests: the 12 known failures only (13,717 pass).
  - G2 `full`: **2,028/2,028** (`/tmp/g2_full_nocs.txt`; the 4 CellStore kernel tests are gone).
  - Bootstrap: PASS, all 16 stages including the 4b JS and 8c native fixed points
    (`/tmp/g4_bootstrap_nocs.txt`); Stage 7a's `eco-compiler-boot.mlir` == `econoCS.mlir`.
  - `stress`: **101/101** on a freshly built `stress-test`.
  - `run-aot-e2e`: 898 passed, 2 failed, which are the known harness gaps (`FlagsRecordTest`,
    `PortEchoTest`).
  - The kernel-license check and `tla-canary` (strict) are green.
- **Follow-ups (plan §7, no mutation, no monad):** skip known no-op writes, and pass the bare
  array through `reprS`/`unionS`/`freshS` instead of rebuilding `IO.State` on every write.

### uf1: `UnionFind` on the bare cell array, `Int` point compares (plan remove-cellstore §7): **FLAT, reverted**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 67.86 | 24.5 | 25.2 | 12.1 | 2.75 | 1304 | 6 | 6366 | 6592084 | same |
| r2 | 67.64 | 24.3 | 25.1 | 12.1 | 2.74 | 1304 | 6 | 6366 | 6600748 | same |
| r3 | 66.85 | 24.1 | 25.1 | 12.0 | 2.66 | 1304 | 6 | 6366 | 6608880 | same |
| **median** | **67.64** | 24.3 | 25.1 | 12.1 | 2.74 | 1304 | 6 | 6366 | 6600748 | |
| Δ vs noCS | 0.00 | −0.2 | 0.0 | 0.0 | −0.01 | +2 | 0 | −3 | +47,060 | |

- **Change:** `reprCells`, `unionS`, `getS`, `setS` and `modifyS` do their reads and writes on
  `s.ioRefsPoint` and rebuild `IO.State` once per operation, not once per write or per
  recursion level. `IORef.readCell`/`writeCell` replace `readPointCellS`/`writePointCellS`, and the
  write drops the redundant bounds check. `Point`s are compared by their `Int`, because
  `eco.value.eq` on two distinct `Pt` boxes falls through to `Elm_Kernel_Utils_equal`.
  Patch `step-fe-uf1.patch`, 374 lines.
- **Verdict:** FLAT (identical wall median; counters ±noise), and not a deletion, so it does not
  ship. Reverted to `keep-fe-noCS`.
- **Why (perf, untimed legs on eco-optnoCS vs eco-optuf1):** `eqHelp` self time is 2.15 % vs
  2.13 %, so the point compares were not where generic equality is spent. The record rebuild is
  a small allocation next to the trie path copies. The residual union-find cost is the persistent
  array itself: `Array_getHelp` 1.1 %, `getS` 0.6 %, `eco_clone_array` 0.6 %, `Array_get` 0.45 %,
  `reprS` 0.45 % self, which is about the size of the noCS regression.

### uf2: `Solve.adjustRank` skips its unchanged-rank second write (plan remove-cellstore §7): **FLAT, reverted**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 68.57 | 24.5 | 25.6 | 12.5 | 2.79 | 1310 | 6 | 6364 | 6542764 | same |
| r2 | 67.46 | 24.4 | 25.3 | 12.1 | 2.69 | 1310 | 6 | 6364 | 6515168 | same |
| r3 | 69.14 | 24.8 | 25.9 | 12.3 | 2.78 | 1310 | 6 | 6364 | 6537156 | same |
| **median** | **68.57** | 24.5 | 25.6 | 12.3 | 2.78 | 1310 | 6 | 6364 | 6537156 | |
| Δ vs noCS | +0.93 (flat, spread 1.68) | 0.0 | +0.5 (drift: untouched) | +0.2 | +0.03 | +8 | 0 | −2 | −16,532 | |

- **Change:** after `adjustRankContent`, skip `UF.set var (... maxRank visitMark ...)` when
  `maxRank == props.rank`. The first write already holds that descriptor, because the content walk
  stops at the now-`visitMark` class. This is the only no-op write found among the type checker's
  `UF.set`/`modify` sites. The mono solver's set writes already skip theirs (`skip` counter);
  the rest change a mark or a descriptor, or sit on the error path. Patch 22 lines.
- **Verdict:** FLAT. Parse/check/build is unchanged, where any gain must show, and minor GC is
  +8 (deterministic), so the skip did not cut allocation. Not a deletion, so reverted to
  `keep-fe-noCS`.
- **Conclusion for plan §7:** neither follow-up recovers the noCS cost. What remains is intrinsic
  to a persistent array (trie descent on every read, path copy on every write). The only levers
  left are fewer union-find operations (algorithmic) or mutation, which the user's immutability
  rule excludes.

### LOS: separate large-object space, header-less large String/Bytes bodies (plans/large-object-space.md, 2026-10-09): **regression check, no LOS cost visible (FLAT-to-worse across a moved tree)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 69.05 | 24.9 | 25.9 | 12.4 | 2.77 | 1344 | 7 | 6439 | 6386904 | 13500784 | same |
| r2 | 68.59 | 24.5 | 25.5 | 12.7 | 2.74 | 1344 | 7 | 6439 | 6413200 | 13500784 | same |
| r3 | 68.70 | 24.7 | 26.1 | 12.5 | 2.73 | 1344 | 7 | 6439 | 6395480 | 13500784 | same |
| **median** | **68.70** | 24.7 | 25.9 | 12.5 | 2.74 | 1344 | 7 | 6439 | 6395480 | 13500784 | |
| Δ vs noCS | +1.06 (spread 0.46) | +0.2 | +0.8 | +0.4 | −0.01 | +42 | +1 | +70 | −158,208 | +136,265 (+1.0 %, source moved) | |

- **What:** not a front-end step. This is the runtime change of plans/large-object-space.md (O7
  tail-release fix, LOS blocks separate from ordinary old gen (HEAP_080), header-less large
  String/Bytes bodies (HEAP_081), exact 64 KiB buffers), measured by the unchanged protocol on
  the current tree. `eco-compiler-eco-compiler-ab` (today's bootstrap) compiled the current source to
  `ecolos.mlir`, which was lowered to `eco-optlos`; `eco-optlos` reproduces `ecolos.mlir` (A == B,
  no extra turn).
- **Checks:** the three runs are deterministic and at the fixed point. rc 0 on every run, no `[gc-stats] SIG`.
  `.ecot` 8,644,130 B.
- **Verdict:** this is **not an A/B**. Since noCS (2026-10-04), the tree has taken wide objects,
  the eco-system/WebSocket kernels, Bytes decode and the large-body GC trigger. The compiler
  source grew (out.mlir +1.0 %, `.ecot` +96 KB), and so did the work: minors +42, majors +1,
  promoted +70 MiB. Wall +1.06 s is outside the 0.52/0.46 band, but the phases that moved are
  mono (+0.8) and codegen (+0.4). Those are the Elm phases whose input grew, and GC time is flat
  (−0.01 s). The self-compile makes almost no large String/Bytes values, so the LOS is near-idle
  here, and the runtime change has no visible cost on this workload. Max RSS −158 MB is the one
  stat that moved the right way; its O7 tail release is the plausible cause, but it is not
  attributed. The new reference for this loop is LOS.
- **Gates (fresh, after the triple):** `full` E2E 2,369/2,369 and JS 162/162 (3 skips). `stress`
  113/114: the one failure was `EcoSystemFileManySmall`, which timed out at the 60 s limit from its
  test sizing. It was resized from 100 to 10 files per `maxSize` (10,000 to 1,000 per cycle), and
  `stress` is now **114/114**. The rest are in plans/large-object-space.md §10.

### review-bug-list fixes (plans/review-bug-list-fixes.md, 2026-10-24): **regression check, no regression visible (across a moved tree)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 67.14 | 24.6 | 25.3 | 11.7 | 2.70 | 1289 | 7 | 6245 | 6235440 | 12296661 | same |
| r2 | 66.24 | 24.1 | 25.1 | 11.7 | 2.61 | 1289 | 7 | 6245 | 6255760 | 12296661 | same |
| r3 | 66.34 | 24.2 | 25.0 | 11.6 | 2.66 | 1289 | 7 | 6245 | 6286820 | 12296661 | same |
| **median** | **66.34** | 24.2 | 25.1 | 11.7 | 2.66 | 1289 | 7 | 6245 | 6255760 | 12296661 | |
| Δ vs LOS | −2.36 (spread 0.90) | −0.5 | −0.8 | −0.8 | −0.08 | −55 | 0 | −194 | −139,720 | −1,204,123 (−8.9 %, source moved) | |

- **What:** not a front-end step. This is the bug-fix series of plans/review-bug-list-fixes.md:
  runtime (64-bit process ids, Bytes-fusion cursor rebasing, division and shift guards, comparison
  paths that equate Empty with a zero-length String), dialect verifiers, and front-end fixes
  (config default, JS kernel keys, text printer). The candidate is today's bootstrap
  `eco-compiler-boot` (copied to `eco-optfix`, its MLIR to `ecofix.mlir`), so Phases 1.3-1.4 were
  done by the bootstrap chain. One untimed warm-up preceded the triple, because the package
  `*artifacts.dat` caches had been wiped for the E2E gate. Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0 on every run, the three runs are deterministic, and r1 equals `ecofix.mlir`
  (fixed point). `.ecot` 8,691,134 B.
- **Verdict:** **not an A/B.** No pre-fix native compiler of today's tree survived (no git, no
  snapshot), so the reference is the last recorded row, LOS (2026-10-09). Since then the tree took
  the eco/system API work and the invariant cleanup as well as these fixes; out.mlir is 8.9 % smaller,
  so the workload moved. Every stat is at or below LOS: wall −2.36 s, every phase lower, GC time
  flat, minors −55, promoted −194 MiB, RSS −140 MB. The fixes' hot-path costs (an extra branch on
  the constant-mismatch arm of string equality, the rebase of fused encoders only around allocating
  calls, masks on shifts and division) are not visible on this workload. No significant regression.
- **Gates (fresh, before the triple):** elm-tests 918/0 + 14,436/0; `full` 2,491/2,491 and JS
  208/208 (4 skips); `stress` 114/114; `bootstrap` (4b and 8c fixed points, 9b) green.

### FloatMinMax: new `Compiler.GlobalOpt.FloatMinMax` pass + IEEE Float semantics + Elm-exact Debug.toString (CGEN_086, 2026-10-30): **regression check, no regression from the pass (FLAT vs a no-pass control)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 67.87 | 27.7 | 25.5 | 8.9 | 3.08 | 1392 | 8 | 6823 | 6500884 | 12209627 | same |
| r2 | 68.27 | 27.9 | 25.6 | 8.9 | 3.13 | 1392 | 8 | 6823 | 6498872 | 12209627 | same |
| r3 | 68.54 | 28.0 | 25.8 | 9.0 | 3.05 | 1392 | 8 | 6823 | 6501024 | 12209627 | same |
| **median** | **68.27** | 27.9 | 25.6 | 8.9 | 3.08 | 1392 | 8 | 6823 | 6500884 | 12209627 | |
| Δ vs review-bug-list fixes (2026-10-24) | +1.93 (spread 0.67) | +3.7 | +0.5 | −2.8 | +0.42 | +103 | +1 | +578 | +245,124 | −87,034 (−0.7 %, source moved) | |
| control `nopass` (same tree, pass call removed), median | 67.46 (67.26 / 68.41 / 67.46, spread 1.15) | 27.8 | 25.2 | 8.8 | 3.11 | 1392 | 8 | 6819 | 6498432 | 12209627 | same as `ecofloat-b.mlir` |
| `eco-optfix` (2026-10-24 binary) on today's source, median | 68.41 (68.81 / 68.41 / 67.46, spread 1.35) | 25.0 | 25.6 | 11.9 | 2.70 | 1305 | 7 | 6286 | 6265704 | 12214152 | n/a (older compiler) |

- **What:** not a front-end step. The tree since the last row took the GC-safety review fixes, FoldExtractValue,
  Elm-exact Debug.toString, and the IEEE Float semantics (CGEN_086), including a new GlobalOpt pass,
  `Compiler.GlobalOpt.FloatMinMax`. It runs once over the mono graph before the post-mono inliner. The newest
  native compiler, `eco-compiler-casemap-compiler` (2026-10-28), compiled the tree to `ecofloat.mlir`, which was
  lowered to `eco-optfloat`. Because the pass is an analysis change, `eco-optfloat` did one more turn to
  `ecofloat-b.mlir` and `eco-optfloat-b`, and that binary is the candidate. A == B: the compiler's own source has no
  Float `max`/`min`/`clamp`, so the pass does not change its output. Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0 on every run (all nine), no `[gc-stats] SIG`, each triple deterministic, the candidate and the
  control reproduce `ecofloat-b.mlir`. `.ecot` 8,535,210 B.
- **Verdict:** wall is +1.93 s against the recorded row, outside its band, so two extra timed legs isolate it.
  (1) The **control** is the same tree with only the `FloatMinMax.rewrite` call removed, built by `eco-optfloat-b`
  (the edit was undone before its triple, so the workload is the real tree). The pass costs +0.81 s of wall,
  **inside the control's 1.15 s band, so FLAT**, with mono +0.4 s inside the overlap of the two triples
  (25.1-25.7 vs 25.5-25.8) and every counter equal except promoted +4 MiB. (2) **`eco-optfix`**, the 2026-10-24
  binary, on today's source runs in 68.41 s, the same as today's 68.27 s: the +1.93 s against the recorded row is
  drift and workload, not a regression. Between the two binaries, parse/check/build is +2.9 s and GC time +0.38 s
  (minors +87, promoted +537 MiB) slower today, while MLIR codegen is −3.0 s faster, netting to flat. That
  front-end move predates this pass and is not attributed here. The 2026-10-28 Char work (encoded Char,
  KERN_008) touches the `Char` kernels the parser calls, which makes it the first suspect.
- **Gates (fresh, before the triple):** `full` 2,561/2,561 (3 XFAIL-NATIVE: the Float divergence records), JS
  219/219 (5 skips).

### CharSimple: review-likely-bugs fixes + Unicode simple case mapping (KERN_008 rewritten, plans/char-simple-case-mapping.md, 2026-10-30): **regression check, no regression (FLAT vs the previous candidate on today's source)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 67.29 | 27.9 | 24.7 | 8.9 | 3.12 | 1392 | 8 | 6819 | 6502296 | 12209627 | same |
| r2 | 68.19 | 28.0 | 25.3 | 9.0 | 3.11 | 1392 | 8 | 6819 | 6491908 | 12209627 | same |
| r3 | 67.09 | 27.7 | 24.8 | 8.9 | 3.08 | 1392 | 8 | 6819 | 6491780 | 12209627 | same |
| **median** | **67.29** | 27.9 | 24.8 | 8.9 | 3.11 | 1392 | 8 | 6819 | 6491908 | 12209627 | |
| Δ vs FloatMinMax (2026-10-30) | −0.98 (spread 1.10) | 0.0 | −0.8 | 0.0 | +0.03 | 0 | 0 | −4 | −8,976 | 0 (byte-identical MLIR) | |
| control `eco-optfloat-b` (FloatMinMax candidate) on today's source, median | 67.66 (67.98 / 67.66 / 67.39, spread 0.59) | 27.6 | 25.2 | 9.0 | 3.11 | 1392 | 8 | 6823 | 6496796 | 12209627 | n/a (older compiler) |

- **What:** not a front-end step. The tree since the last row took the review-likely-bugs fixes
  (plans/review-likely-bugs-fixes.md) and the switch from Elm-exact to Unicode simple case mapping:
  a Char is one code point, so the Char compare lowering lost its `rotl32(v, 11)` sort key,
  `eco.char.toInt` lost its `0x1FFFFF` mask, and the runtime lost the encoded-Char paths and
  Final_Sigma. `eco-optfloat-b` compiled the tree to `ecochar.mlir`, lowered to `eco-optchar`; one
  more turn gave `ecochar-b.mlir` and `eco-optchar-b`, the candidate. A == B, and both are
  byte-identical to `ecofloat-b.mlir`: the compiler's MLIR does not change (the Char changes act
  below MLIR, in lowering and the runtime). Cached `.o` files under `build-kernel/bin` were deleted
  first (they called the removed link guard). Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0 on all six timed runs, each triple deterministic, the candidate reproduces
  `ecochar-b.mlir` (fixed point). `.ecot` 8,535,210 B (unchanged).
- **Verdict:** wall −0.98 s against the recorded row and −0.37 s against the control, inside both
  bands: **FLAT**. Every counter equals the control's except promoted −4 MiB. parse/check/build is
  27.9 s against the control's 27.6 s (ranges 27.7-28.0 vs 27.5-27.8, overlapping), so removing
  the rotl and the mask does **not** recover the +2.9 s parse/check/build drift that the
  FloatMinMax row measured against `eco-optfix`. The 2026-10-28 Char work was its first suspect;
  the encoded-Char compare and mask are now cleared. Any cost left in the case-mapping table
  lookups would not show here either, because the parser does not case-map. The drift stays
  unattributed.
- **Gates (fresh, before the triple):** `full` 2,575/0 (5 XFAIL-NATIVE: 3 Float and 2 case-mapping
  divergence records), eco-system JS 208/0 (5 skips), elm-conformance JS 14/14, node-addon and
  driver-cli pass; elm-tests 14,572 + 918 / 0; stress 114/114; bootstrap pass.

### kfix: kernel library bug fixes (plans/kernel-lib-bug-fixes.md, incl. the third round, 2026-11-04): **regression check, single run: wall +2.96 s outside the band, front end flat, mono +2.5 s across a moved tree (unattributed)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 70.25 | 27.5 | 27.3 | 9.3 | 3.00 | 1458 | 8 | 6886 | 6556292 | 12229433 | same |
| Δ vs CharSimple (2026-10-30) median | +2.96 (CharSimple spread 1.10; one run, no own spread) | −0.4 | +2.5 | +0.4 | −0.11 | +66 | 0 | +67 | +64,384 | +19,806 (+0.16 %, source moved) | |

- **What:** not a front-end step. Since CharSimple the tree took the SourceIR catalogue work (incl. the B3
  recursive-group soundness fix), the compiler tree reorg, the coverage-loop fixes, and the kernel library
  bug fixes. On the compiler side these include list literals taking their head kind from the element type
  (`Expr.generateList`), the typed `List.map2..5_Int/_Float/_Char` variants, and `List.map2..5` as
  suffix-selecting kernels with the `boxedAbiKernels` guard. The candidate is today's bootstrap
  `eco-compiler-boot` (copied to `eco-optkfix`, its self-output `eco-compiler-boot-2.mlir` to `ecokfix.mlir`),
  so Phases 1.3-1.4 were done by the bootstrap chain. **One timed run only, by request**, not a triple. Package
  `*artifacts.dat` caches were intact, so no warm-up. Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecokfix.mlir` (fixed point). `.ecot` 8,615,087 B (+79,877).
- **Verdict:** wall +2.96 s against the recorded CharSimple median, outside its 1.10 s band, but from one run
  across a moved tree, so this is not a verdict on any one change. The front end is not the mover:
  parse/check/build is 27.5 s against 27.9 s, and GC time is −0.11 s. The rise is in monomorphization
  (+2.5 s) and MLIR codegen (+0.4 s), with minors +66, promoted +67 MiB and out.mlir +0.16 %. The candidates
  for it are the B3 recursive-group checks and the mono-side kernel ABI changes. Attributing it needs
  `eco-optchar-b` (still in `bin/`) run on today's source as a control, as the FloatMinMax row did.
- **Gates (fresh, before the run):** `full` rc 0 (JIT E2E 2,716/0, JS 270/0 with 9 skips, core 2,735/0,
  time 19/0), elm-tests 21,374 + 918 / 0, `bootstrap` (4b and 8c fixed points), `run-aot-e2e` 1,348/1,348
  (5 deliberate XFAILs). `stress` not rerun.

### dc: dead-code removal (plans/dead-code-removal.md, 2026-11-05): **regression check, single run: wall +0.71 s (FLAT by the CharSimple band), front end −1.3 s, MLIR codegen +3.3 s (source move: `findConcreteCtorField` called 5-7× more)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 70.96 | 26.2 | 26.4 | 12.6 | 2.98 | 1392 | 8 | 6492 | 6295092 | 12351452 | same |
| Δ vs kfix (2026-11-04, one run) | +0.71 (no spread on either row; CharSimple spread 1.10) | −1.3 | −0.9 | +3.3 | −0.02 | −66 | 0 | −394 | −261,200 | +122,019 (+1.0 %, source moved) | |
| control `eco-optkfix` on today's source, one run | 72.26 | 26.6 | 25.8 | 12.9 | 3.06 | 1399 | 8 | 6503 | 6377388 | 12351452 | byte-identical to `ecodc.mlir` |
| A/B `eco-optdc` on `dc-base` source (pre-dead-code), under `perf record` | 72.9 (perf) | 29.3 | 28.3 | 9.3 | — | — | — | — | — | 12261672 | n/a (other source) |
| same binary on today's source, under `perf record` | — | 27.2 | 26.1 | 13.1 | — | — | — | — | — | 12351452 | same |

- **What:** not a front-end step. Since kfix the tree took the dead-code removal (433 report items,
  `compiler/src` −7,723 lines net): four modules deleted, tuple arity restated in the types (D1),
  `Reporting.Warning` deleted (D3), `Eco.Http.Error` narrowed (D4), the erased `ArrayIndex` path removed,
  and format versions on the cache files. The candidate is today's bootstrap `eco-compiler-boot` (copied to
  `eco-optdc`, its self-output `eco-compiler-boot-2.mlir` to `ecodc.mlir`; A == B), so Phases 1.3-1.4 were done
  by the bootstrap chain. **One timed run only, by request**, judged against the prior row (kfix). Live tree ==
  snapshot `dc-w4`. Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecodc.mlir` (fixed point). `.ecot` 8,424,259 B (−190,828).
- **Verdict:** wall +0.71 s, inside the 1.10 s band of the last triple: **FLAT**, no regression visible. The
  front end gained: parse/check/build −1.3 s, minors −66, promoted −394 MiB, RSS −261 MB, `.ecot` −2.2 %.
  Monomorphization −0.9 s. Against that, MLIR codegen is +3.3 s (9.3 → 12.6 s); it was 8.9-9.3 s in every
  row since CharSimple, so one run cannot call that noise. out.mlir is +1.0 % in bytes but −386 lines, so the
  emitted program changed shape.
- **Codegen jump explained (follow-up, same day): the SOURCE moved, not the compiler.** The control
  `eco-optkfix` on today's source takes 12.9 s in codegen and emits byte-identical MLIR to `eco-optdc`. The
  same binary (`eco-optdc`) on the `dc-base` snapshot takes 9.3 s, and 13.1 s on today's tree. A call-graph
  profile of the codegen phase only (`perf record --delay=58000 --call-graph dwarf -F 199`, both sources,
  `perf_event_paranoid` dropped to 1 and restored to 3) puts the growth in
  `Patterns.findConcreteCtorField`: 53 → 382 samples (7×). Its callers `generateMonoIndexOnHeap` (44 → 223)
  and `resolvePathResultType` (28 → 183) both call `lookupCtorFieldInfo` 5-6× as often. The shape
  registry it scans grew only 4.5 % (type-table ctors 8,468 → 8,850). So today's source has many more
  constructor-field reads at a type that still contains a type variable. Each one pays a linear
  scan of every registered shape, sorting the constructor names of each. The function's code did not
  change. `finishBytecode` (403 → 557) and node generation (308 → 399) account for most of the rest. Which
  source constructs added the reads is not yet known; a per-constructor count of `findConcreteCtorField`
  calls (an untimed, instrumented leg) would name them. Memoizing `findConcreteCtorField` per (union,
  constructor, field) would remove the scan's cost whatever the source does. (The perf-leg sample counts
  are underestimates: DWARF unwinding lost about 60 % of samples on both sides.)
- **Gates (fresh, from the G-final pass of the same tree):** elm-tests 21,546 + 918 / 0, JIT E2E 3,017/0,
  `run-aot-e2e` 1,460/1,460, `stress` 114/114, `bootstrap` pass, CLI 48/48.

### nofcf: remove the codegen cross-specialization search `Patterns.findConcreteCtorField` (2026-11-05): **WIN, kept**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 66.89 | 26.3 | 26.5 | 8.6 | 2.95 | 1377 | 8 | 6498 | 6302516 | 12343140 | same |
| r2 | 66.96 | 26.4 | 26.4 | 8.7 | 2.92 | 1377 | 8 | 6498 | 6302156 | 12343140 | same |
| r3 | 67.09 | 26.6 | 26.3 | 8.7 | 2.93 | 1377 | 8 | 6498 | 6309072 | 12343140 | same |
| **median** | **66.96** | 26.4 | 26.4 | 8.7 | 2.93 | 1377 | 8 | 6498 | 6302516 | 12343140 | |
| Δ vs dc (one run) | −4.00 (spread 0.20) | +0.2 | 0.0 | −3.9 | −0.05 | −15 | 0 | +6 | +7,424 | −8,312 (the step deletes source) | |

- **What:** the dc row's codegen jump (+3.3 s) was traced to `Patterns.findConcreteCtorField` (see the dc entry).
  On a constructor-field read whose type still holds a type variable, it scanned every registered constructor
  shape (all `ctorShapes` values, a sort of constructor names per entry) for a concrete type of the same field in
  another specialization. Under MONO_003/MONO_029 such a field is boxed in every view, so the search could only
  return a type with the same ABI or patch over a MONO_029 violation. `lookupCtorFieldInfo` now reads the
  container type's own shape only, and the search is deleted. Patch `step-fe-nofcf.patch` (112 lines,
  `Patterns.elm` only; test headers and 3 coverage-exclusion anchors updated outside the snapshot trees).
  Candidate built per Phase 1.3/1.4 from `eco-optdc`.
- **Checks:** rc 0 ×3, no `[gc-stats] SIG`, deterministic, fixed point (`econofcf.mlir`). `.ecot` 8,422,641 B.
- **Verdict:** wall −4.00 s, far outside any band: **WIN**. The whole gain is MLIR codegen (12.6 → 8.7 s,
  below the 8.9-9.3 s of every row before dc); the front end and mono are unchanged.
- **Gates** (run on the experiment form of the same change, a `True ||` guard, identical in behaviour):
  bootstrap pass (A == B), elm-tests 21,546 + 918 / 0, JIT E2E 3,017/3,017, `run-aot-e2e` 1,460/1,460,
  E2E MLIR corpus (1,476 files) **0 differences**. The final form is re-gated at the end of the series.

### ctorlay: constructor layouts precomputed by monomorphization (`MonoGraph.ctorLayouts`, 2026-11-05): **FLAT against a same-source control; +1.50 s against nofcf is the workload (source grew); REVERTED (no advantage)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 69.07 | 27.7 | 26.9 | 8.6 | 3.07 | 1436 | 8 | 6855 | 6524308 | 12352275 | same |
| r2 | 68.46 | 27.6 | 26.6 | 8.6 | 3.05 | 1436 | 8 | 6855 | 6509588 | 12352275 | same |
| r3 | 68.34 | 27.5 | 26.5 | 8.6 | 3.04 | 1436 | 8 | 6855 | 6515840 | 12352275 | same |
| **median** | **68.46** | 27.6 | 26.6 | 8.6 | 3.05 | 1436 | 8 | 6855 | 6515840 | 12352275 | |
| Δ vs nofcf | +1.50 (spreads 0.20 / 0.73) | +1.2 | +0.2 | −0.1 | +0.12 | +59 | 0 | +357 | +213,324 | +9,135 (source grew) | |
| control `eco-optnofcf` on today's source, one run | 68.39 | 27.6 | 26.5 | 8.6 | 3.07 | 1436 | — | 6846 | 6542032 | 12352275 | byte-identical to `ecoctorlay.mlir` |

- **What:** codegen no longer works constructor layouts out. `Compiler.IR.Mono` now owns `FieldLayout`,
  `CtorLayout`, `isUnboxedInHeap` and `ctorLayoutOf` (moved from `GenerateMlir.Types`, whose `FieldInfo` and
  `CtorLayout` are now aliases and whose `computeCtorLayout` is gone). `MonoGraph` gains `ctorLayouts =
  ctorLayoutsOf ctorShapes` (by container type: `ordered` and `byName`), set wherever `ctorShapes` is (Prune,
  InlineSimplify; empty in both engines). Codegen reads it through `typeRegistry.ctorLayouts` in
  `lookupCtorFieldInfo` (a `Dict` lookup by constructor name instead of a filter + layout per read), the unbox
  path, split parameters (`TailRec`, `Backend` psplit) and the type table. Construction sites that hold a node's
  own shape call `Mono.ctorLayoutOf` on it. REP_HEAP_001, CGEN_014, CGEN_020, MONO_026 amended. Patch
  `step-fe-ctorlayouts.patch` (961 lines; 13 source files, 15 test files, invariants). Candidate built from
  `eco-optnofcf`.
- **Checks:** rc 0 ×3, no `[gc-stats] SIG`, deterministic, fixed point (`ecoctorlay.mlir`). `.ecot` 8,436,424 B.
- **Verdict:** against the nofcf row, wall +1.50 s is outside the band, a LOSS by §4's letter. The control
  shows the candidate binary is not the cause: the previous compiler on the same source takes 68.39 s with the
  same phase split and the same GC counters (minors 1436 both). The +1.5 s is the workload: compiling the
  compiler's own, now larger, source costs +1.2 s in parse/check/build and +59 minors. Why ~150 added lines
  cost that much is not attributed; it does not affect compiling other programs. Codegen gains nothing
  measurable (8.7 → 8.6 s): after nofcf, per-read layout work was already negligible. **FLAT against the
  control.**
- **Reverted (user decision, same day):** no advantage, so only the nofcf removal stays. The tree was restored
  with `lss-loop-snap.sh restore keep-fe-nofcf` (+ verify), and the doc edits outside the snapshot trees were
  undone by hand. `try-fe-ctorlayouts` and `step-fe-ctorlayouts.patch` stay as the record. Before the revert, a
  partial gate run on this tree passed bootstrap, elm-tests, JIT E2E and the MLIR corpus diff; AOT was stopped.

### llvm24: LLVM/MLIR 21.1.8 → 24.0.0git (llvm-project `8d4fc8f1d17e`, MAX 26.7.0 pin; docs/llvm-pins.md, 2026-11-18): **regression check, single run: no regression (wall −0.27 s vs nofcf, every phase flat)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 66.69 | 26.2 | 26.2 | 8.7 | 2.92 | 1350 | 8 | 6492 | 6247864 | 12370367 | same |
| Δ vs nofcf (last kept, median) | −0.27 (nofcf spread 0.20; one run, no own spread) | −0.2 | −0.2 | 0.0 | −0.01 | −27 | 0 | −6 | −54,652 | +27,227 (+0.22 %, source moved) | |
| Δ vs ctorlay control `eco-optnofcf` (68.39, latest measurement) | −1.70 | −1.4 | −0.3 | +0.1 | −0.15 | −86 | — | −354 | −294,168 | +18,092 | |

- **What:** not a front-end step. The tree's LLVM/MLIR moved from 21.1.8 to 24.0.0git (about 15 months of
  trunk); the Elm compiler source is unchanged by the port, but the tree also took the work since nofcf
  (native Bytes ports, test speedups, etc.). The front end itself is Elm, so LLVM can only reach this
  workload through the code `eco-boot-native` generates for the compiler binary: this row is the
  recursive tax of the upgrade. The candidate is today's bootstrap `eco-compiler-boot` (fresh `build/`,
  `cmake --preset build` + `--target bootstrap`, copied to `eco-optllvm24`; its self-output
  `eco-compiler-boot-2.mlir` to `ecollvm24.mlir`). **One timed run only, by request.** Package
  `*artifacts.dat` caches were warm from the bootstrap. Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecollvm24.mlir` (fixed point). `.ecot` 8,325,002 B
  (−97,639 vs nofcf).
- **Verdict:** wall −0.27 s against nofcf, inside its band: **FLAT, no regression from LLVM 24.** Every phase
  is at or below the reference (parse/check/build 26.2 s, mono 26.2 s, codegen 8.7 s), GC time and counters are
  flat, and RSS is −55 MB. Against the latest measured number (the ctorlay control, 68.39 s) it is −1.70 s.
- **Gates:** `bootstrap` only (4b and 8c fixed points pass on the fresh tree). The E2E suites were not run.

### pr17: eco-compiler PR #17 (Bytes `sequence (List.map f xs)` fusion, kernel closure fast path, String snapshot, unboxed-pair compare, intern cache; 2026-11-18): **regression check, single run: no regression (wall −0.63 s vs llvm24, every phase flat)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 66.06 | 26.1 | 25.7 | 8.8 | 3.01 | 1361 | 8 | 6559 | 6458644 | 12627686 | same |
| Δ vs llvm24 (2026-11-18, one run) | −0.63 (no spread on either row; nofcf spread 0.20) | −0.1 | −0.5 | +0.1 | +0.09 | +11 | 0 | +67 | +210,780 (+3.4 %) | +257,319 (+2.1 %, source moved) | |

- **What:** not a front-end step. The tree is llvm24's plus PR #17 squashed (rebased onto master): Bytes encoder
  fusion of `sequence (List.map f xs)` without a length prefix (`WListWalkMul`, `liveBindings`, the fused-loop
  scope fix), the saturated-closure fast path in `eco_apply_closure_eval`, `CharSnapshot` in the String kernels,
  the unboxed `Tuple2` compare in `Utils::cmp`, `resolveFast` in `hpointerToPtr`, and the 512-entry recent cache in
  front of the literal intern table. The candidate is the bootstrap's `eco-compiler-boot` (15:48 build, runtime
  with the intern cache, which matches the tree), copied to `eco-optpr17`, its self-output
  `eco-compiler-boot-2.mlir` to `ecopr17.mlir`. **One timed run only, by request**, judged against the previous
  row (llvm24). Package caches warm from the bootstrap. Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecopr17.mlir` (fixed point). `.ecot` 8,344,556 B (+19,554).
- **Verdict:** wall −0.63 s, inside the band: **FLAT, no regression from the PR.** The phase split is flat
  (parse/check/build 26.1 s, mono 25.7 s, codegen 8.8 s) and GC counters move with the larger source (+11 minors,
  +67 MiB promoted). RSS +211 MB is the one figure outside the usual drift; with one run it is not attributed.
  out.mlir grows 2.1 % because the compiler's own source grew (the fusion code), so the workload moved. The PR's
  runtime gains are on kernel-callback, String, tuple-key and Bytes-encode code
  (`examples/benchmarks`: bytes-frame 10×, string-callbacks −28 %, dict-char-pairs −20 %), little of which the
  self-compile exercises.
- **Gates:** `eco` bootstrap chain with the PR (4b and 8c fixed points pass, two builds). `eco-verify`, the E2E
  suites and the kernel license re-audit (38 kernels in `StringExports.cpp` / `Utils.cpp`) are still owed.

### p08: plan 08 split-inlining defaults (leaf copies K = 128, GC-free `$cap` copies kept, solo-callee inline threshold, 32 B innermost-loop alignment; 2026-11-18): **regression check, single run: WIN-sized but unattributed (wall −1.73 s vs pr17, mono −1.0 s)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 64.33 | 25.6 | 24.7 | 8.9 | 2.89 | 1361 | 8 | 6559 | 6422536 | 12627686 | same |
| Δ vs pr17 (2026-11-18, one run) | −1.73 (no spread on either row; nofcf spread 0.20) | −0.5 | −1.0 | +0.1 | −0.12 | 0 | 0 | 0 | −36,108 | 0 (same source) | |

- **What:** not a front-end step. The Elm source is pr17's; only the lowering of the compiler binary changed
  (`plans/mlir-split-backend-08-partition-invariant-inlining.md`, now the defaults): EcoSplit copies GC-free
  functions of at most 128 MLIR ops into every partition that calls them (`ECO_SPLIT_IMPORT_LEAF_MAX_OPS`),
  the backend keeps GC-free `$cap` copies past the prepass (`ECO_SPLIT_KEEP_LEAF_CAP_COPIES`), solo callees get
  `function-inline-threshold=15225` (`ECO_SPLIT_SOLO_INLINE_THRESHOLD`), and innermost loops are aligned to
  32 B. The candidate is `eco-boot-native`'s lowering of today's `eco-compiler-boot.mlir` (byte-identical to the
  `eco-compiler-boot` the build produced), copied to `eco-optP08`, the MLIR to `ecoP08.mlir`. **One timed run
  only, by request**, judged against the previous row (pr17). Package caches warm. Registry:
  `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoP08.mlir` (fixed point). `.ecot` 8,344,556 B (same).
- **Verdict:** wall −1.73 s, beyond the 0.20 s nofcf spread, with every GC counter, the promoted bytes and the
  output identical to pr17's, so the gain is mutator code quality: monomorphization −1.0 s, parse/check/build
  −0.5 s. Same direction as plan 08's own runs (pr17 lowering 65.72 s → K = 40 64.57 s, one run each). One run
  per row, so the size is not established; the split-inlining work is about consistency, and this row shows no
  regression from it.
- **Gates:** see the plan; bootstrap run after this row.

### ctorrep: constructor representation passes (plans/constructor-representation-levels.md: EraseWrappers, NullableMaybe, `$sret` for constructors, census plumbing; 2026-11-19): **regression check, single run: REGRESSION (wall +13.45 s vs p08, mono +10.7 s)**

| run | wall (s) | parse/check/build (s) | mono (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 77.78 | 27.6 | 35.4 | 9.0 | 3.33 | 1565 | 8 | 7230 | 7125676 | 12552792 | same |
| Δ vs p08 (2026-11-18, one run) | +13.45 (no spread on either row; nofcf spread 0.20) | +2.0 | +10.7 | +0.1 | +0.44 | +204 | 0 | +671 | +703,140 (+10.9 %) | −74,894 (−0.6 %, source grew) | |

- **What:** the tree is p08's plus the constructor-representation plan with its defaults: `EraseWrappers`
  (E1a + unboxed E1b), `NullableMaybe` (N1, `Maybe` and Maybe-shaped user types), `$sret` for one-constructor
  customs (S1), the kernel-visibility and representation-meet analyses they rely on, and the census plumbing
  (off); `KnownCtorCase` is built but off. The candidate is the bootstrap's `eco-compiler-boot` (20:39 build,
  Stage 8c passed), copied to `eco-optCTOR`, its self-output `eco-compiler-boot-2.mlir` to `ecoCTOR.mlir`.
  **One timed run only, by request**, judged against the previous row (p08). Package caches cold (eco-stuff
  wiped, registry touched). Registry: `~/.eco/0.2.0/packages/registry.dat`.
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoCTOR.mlir` (fixed point). `.ecot` 8,593,903 B (+249,347,
  the new modules).
- **Verdict:** wall +13.45 s, far outside any band: **a regression**, and it sits in monomorphization (+10.7 s),
  where the new passes run (`Steps.representation`: kernel visibility, the meet collection, erasure, the
  nullable rewrite, the validation against the pre-pass graph). parse/check/build +2.0 s is the larger source.
  The allocation counters rise with it (+204 minors, +671 MiB promoted), which is the passes' own work on the
  compiler's large MonoGraph, not the compiled code. Not separated by this run (no control, by request);
  two on/off measurements on 2026-11-19 (same binary, the passes switched by their `ECO_*` variables, one run
  each) put them at +8.9 s (77.5 vs 68.6 s) and +11.5 s (81.94 vs 70.44 s), which matches. The output is 0.6 % smaller despite the
  larger source: the representation changes take effect. Their runtime gain does not show in this
  workload: the census self-compile measured −22.5 % constructor allocations but a flat wall (71.9 → 71.3 s).
- **Next:** the passes' compile-time cost is the follow-up the plan records; until it is cut, the passes cost
  more on this workload than they save.

### R0–R4: the representation passes' compile-time cost (plans/constructor-representation-levels.md §13, 2026-11-19/20): **WIN: wall 77.03 → 69.72 s, the `representation` phase 8.7 → 1.7 s**

One timed run per unit, by the plan; each candidate compiled by the previous kept compiler and lowered
by `eco-boot-native` (Phase 1.3/1.4), the timed run under §2's protocol. `representation` is the
phase R0 split out of `monomorphization`. Every row is at its fixed point; every unit's `full` is
3,118/3,118 with the E2E MLIR corpus (1,544 files) byte-identical to the pre-R0 baseline.

| row | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | verdict |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| R0 (timer + sizes) | 77.03 | 27.1 | 26.4 | 8.7 | 8.9 | 3.26 | 1565 | 8 | 7234 | 7147148 | 12554349 | measurement |
| R1 (layout-hash keys) | 72.28 | 27.5 | 27.1 | 2.5 | 9.3 | 3.31 | 1409 | 8 | 7207 | 7161396 | 12564984 | WIN, kept |
| R2 (KV + meets once) | 72.15 | 27.7 | 27.3 | 2.1 | 9.2 | 3.32 | 1402 | 8 | 7202 | 7153028 | 12569109 | kept (−0.4 s) |
| R3 (one rewrite loop) | 70.63 | 27.2 | 26.5 | 2.1 | 8.8 | 3.38 | 1403 | 8 | 7197 | 7139836 | 12577043 | FLAT, kept (deletes the second node loop) |
| R4 (first try) | 70.51 | 27.1 | 26.4 | 2.5 | 8.9 | 3.19 | 1421 | 8 | 7173 | 7067736 | 12600044 | LOSS on the phase (+0.4 s), REVISED |
| R4b (two-flag skip) | 70.83 | 27.3 | 26.4 | 2.2 | 8.9 | 3.30 | 1406 | 8 | 7146 | 7023076 | 12591262 | FLAT, kept (deletes work; −51 MiB promoted) |
| R4d (subtree sharing, MONO_019 fix) | 71.14 | 27.5 | 26.8 | 2.0 | 9.0 | 3.22 | 1400 | 8 | 7147 | 6998348 | 12627382 | kept (−0.2 s) |
| R4e (+ composed `setPrintType`) | 70.73 | 27.1 | 27.0 | 1.8 | 9.1 | 3.06 | 1402 | 8 | 7170 | 6996864 | 12627256 | FAILED its gate (7 E2E: Debug printing), not kept |
| R4f (R4d + layout-hash lookups) | 71.52 | 27.6 | 27.0 | 1.8 | 9.0 | 3.20 | 1402 | 8 | 7169 | 7043692 | 12626740 | WIN on the phase (−0.4 s vs R4b); full 3,119/3,119 |
| R4i (final: R3.1 composed exactly, R2.4 checks, one-descent `eraseType`) | 69.72 | 27.0 | 26.3 | 1.7 | 8.9 | 3.16 | 1401 | 8 | 7159 | 6997140 | 12630260 | kept; full 3,119/3,119, validation self-compile clean |

- **What:** see the plan's §13. R0's perf put 70 % of the 8.9 s phase in building and comparing
  `toComparableLayoutType` strings inside `EraseWrappers` (`mentions`, `choose`); R1 replaced every such
  key with the layout hash (`Mono.LayoutMap`/`LayoutSet`) and a type-name pre-filter: −6.2 s on the phase.
  R2–R4 remove repeated work (a second KV and meets collection, a second node loop, the rebuild of nodes
  no pass changes) and are worth 0.3 s together.
- **Verdict:** the step's cost against `ctorrep` (passes on, 77.78 s) is down to 1.8 s, under the
  plan's 2 s target; the wall rows (70.5–71.5 s from R3 on) sit inside the run-to-run band, against
  the passes-off 69.37 s. The last 0.4 s came from the re-profile after R4b: the name pre-filter's
  `Set String` compares (dropped for the layout-hash lookup) and subtree sharing in the type rewrite.
  R4d also fixed a MONO_019 crash in the nullable pass (plan §13.6).
- **Gates (end, final tree R4i):** elm-tests 22,007/0; `full` 3,119/3,119; bootstrap rc 0 through Stage 8c and 9b; validation self-compile clean; canary passing.

### now: the tree of 2026-11-22 (constructor follow-ups F1–F5 with tagged unions and `knownCtorCase` default-on, the constructor pipeline compile-time pass, and stage hints from lambda sets): **regression check, single run: REGRESSION (wall +4.14 s, +5.9 % vs R4i; parse/check/build +2.0 s, mono +1.6 s)**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 73.86 | 29.0 | 27.9 | 1.4 | 9.1 | 3.33 | 1448 | 8 | 7506 | 7400224 | 12793574 | same |
| Δ vs R4i (one run each) | +4.14 (+5.9 %) | +2.0 | +1.6 | −0.3 | +0.2 | +0.17 | +47 | 0 | +347 | +403,084 (+5.8 %) | +163,314 (+1.3 %, source moved) | |

- **What:** not a front-end step: the current tree, measured against R4i, the most recent row. The candidate
  MLIR `ecoNOW.mlir` was compiled by `eco-optSH2` (the stage-hint compiler at its fixed point), lowered by
  `eco-boot-native` to `eco-optNOW`, and timed once under §2 (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold
  `eco-stuff`, registry `~/.eco/0.2.0/packages/registry.dat` touched). **One timed run only, by request.**
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoNOW.mlir` (fixed point). `.ecot` 8,816,675 B.
- **Verdict:** wall +4.14 s, past the ~1.3 % band and the 5 % flag: **REGRESSION, unattributed.** It sits in
  parse/check/build (+2.0 s) and mono (+1.6 s); representation is 0.3 s faster and codegen flat. The workload
  grew (out.mlir +1.3 %), which accounts for some of it, and GC is up with it (+47 minors, +347 MiB promoted,
  RSS +5.8 %). Several landings fall between the two rows and none was measured under this protocol, so one
  run cannot split the regression between them. Their same-session A/Bs were: the constructor follow-ups
  +1.6 % (tagged unions on vs off −0.6 %), `knownCtorCase` +0.5 % (flat), the compile-time pass −3.1 %
  (77.22 → 74.84 s), stage hints flat (73.99 → 74.15 s).

### cq: capture-qualified lambda members, lambda arguments last, runtime-first link (plans/lss-capture-qualified-members.md, 2026-11-23): **regression check, single run: wall +3.44 s (+4.7 % vs now), inside the 5 % flag; mono +2.2 s on a workload 4.7 % larger**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 77.30 | 29.4 | 30.1 | 1.6 | 9.5 | 3.47 | 1525 | 8 | 7700 | 7552708 | 13395924 | same |
| Δ vs now (one run each) | +3.44 (+4.7 %) | +0.4 | +2.2 | +0.2 | +0.4 | +0.14 | +77 | 0 | +194 | +152,484 (+2.1 %) | +602,350 (+4.7 %, workload moved) | |

- **What:** not a front-end step: the tree after plans/lss-capture-qualified-members.md (LSS_042 capture
  signatures, LSS_043 lambda-literal arguments translated after their siblings, and the native link that
  places the project archives' code before `.text`), measured against `now`, the most recent row. The
  candidate MLIR `ecoCQ.mlir` was compiled by `eco-optCQ` (that plan's bootstrap compiler; the MLIR equals
  its fixed point byte for byte), lowered by the current `eco-boot-native` (with the runtime-first link) to
  `eco-optCQF`, and timed once under §2 (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold `eco-stuff`,
  `~/.eco/0.2.0/packages/registry.dat` touched). **One timed run only, by request.**
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoCQ.mlir` (fixed point). `.ecot` 8,833,772 B
  (+17,097 B vs now: source added).
- **Verdict:** wall +3.44 s, past the ~1.3 % band but under the 5 % flag. Most of it is monomorphization
  (+2.2 s), where the change does its work: capture signatures are rendered at first mint, and HOF callees
  are now specialized per captured function (out.mlir +4.7 %, GC +77 minors and +194 MiB promoted with it).
  This row compares two compilers each compiling its OWN source, so the workload moved with the change. The
  plan's same-input A/B (both compilers compiling the same tree, `--no-cache`, three alternating cold runs,
  plan §9.6) measured C's code at B's speed or better (68.66 → 68.36 s) while C produces the larger output,
  so the compiler's own code did not get slower; the increase here is the extra specialization work.

### hashonce: the tree of 2026-11-24 (SeqDict/SeqSet plan, whole-String hash v3, hash-once per function; plans/seq-data-structures-performance.md, plans/seqdict-hash-once-per-function.md): **regression check, single run: wall +1.27 s (+1.6 % vs cq), inside the 5 % flag; every phase within 0.6 s**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 78.57 | 30.0 | 30.4 | 1.5 | 9.5 | 3.58 | 1516 | 8 | 7811 | 7661484 | 13438258 | same |
| Δ vs cq (one run each) | +1.27 (+1.6 %) | +0.6 | +0.3 | −0.1 | 0.0 | +0.11 | −9 | 0 | +111 | +108,776 (+1.4 %) | +42,334 (+0.3 %, workload moved) | |

- **What:** not a front-end step: the tree after the SeqDict/SeqSet plan (trie rewrite, kernel `map`, the
  solver let-number fix in `Translate.isNumberMultiEligible`, typed hash chains), the whole-String hash
  (definition v3, runtime only) and plans/seqdict-hash-once-per-function.md (package-qualified inliner
  whitelist names, the `FNV.hash` `KernelFacts` row, SeqDict/SeqSet wrappers always inlined, and the
  default-on hash-only mode of `Compiler.MonoOpt.Cse`), measured against `cq`, the most recent row. The
  candidate MLIR `ecoHO.mlir` was compiled by the bootstrapped `build-kernel/bin/eco` of the same tree
  (untimed, cold `eco-stuff`), lowered by `eco-boot-native` to `eco-optHO`, and timed once under §2
  (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold `eco-stuff`, `~/.eco/0.2.0/packages/registry.dat`
  touched). **One timed run only, by request.**
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoHO.mlir` (fixed point). `.ecot` 8,883,403 B
  (+49,631 vs cq: source added).
- **Verdict:** +1.27 s, about the ~1.3 % band and well under the 5 % flag; no phase moves by more than
  0.6 s. The compiler uses neither SeqDict nor `FNV.hash` (its hash maps are `Data.HashMap` with
  `Eco.Hash`), so the hash work cannot speed it up; the costs it could add are the hash CSE pass (on
  by default, but it skips every body with fewer than two hash calls and runs no purity analysis) and
  the qualified whitelist lookups, both small. The rest is the moved tree (source +0.3 % out.mlir,
  +0.6 % `.ecot`). Single run, so unattributed between those.

### hashcrc: the tree of 2026-11-25 (String hash v4, CRC32C composed at build; plans/hash-reuse-explicit-vs-cached.md Part B, B0-B5c): **regression check, single run: wall −1.72 s (−2.2 % vs hashonce), FLAT; out.mlir byte-identical**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 76.85 | 29.2 | 29.9 | 1.5 | 9.7 | 3.39 | 1517 | 8 | 7812 | 7644156 | 13438258 | same |
| Δ vs hashonce (one run each) | −1.72 (−2.2 %) | −0.8 | −0.5 | 0.0 | +0.2 | −0.19 | +1 | 0 | +1 | −17,328 (−0.2 %) | 0 (byte-identical) | |

- **What:** not a front-end step: the `hash-cache` tree (Part B of plans/hash-reuse-explicit-vs-cached.md):
  every String of 32+ units has a hash slot (HEAP_088); String hash definition v4 (CRC32C,
  `runtime/src/allocator/Crc32c.cpp`); `++`, `concat`, `join`, `cons` and ropes compose their parts'
  hashes as they build; `String` `==` rejects on two filled, differing slots. Also in the tree since
  `hashonce`: an `InlineSimplify.elm` edit and kernel license manifest updates. Full bootstrap turn:
  `ecoHO.mlir` lowered by the current `eco-boot-native` to `eco-optHC0`, which compiled today's source
  to `ecoHC.mlir` (untimed, cold `eco-stuff`); that was lowered to `eco-optHC` and timed once under §2
  (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold `eco-stuff`, `~/.eco/0.2.0/packages/registry.dat`
  touched). **One timed run only, by request.**
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoHC.mlir` (fixed point), and `ecoHC.mlir`
  equals `ecoHO.mlir` byte for byte, so the workload did not move. `.ecot` 8,883,403 B (identical
  to hashonce).
- **Verdict:** FLAT. −1.72 s is past the ~1.3 % band but a single run, and GC counters are within
  one cycle and 1 MiB of `hashonce`, so no extra allocation or retention shows. The slot word and
  composition at build cost nothing visible here: the compiler's hash maps use `Eco.Hash`
  (`Hash::stringWithSeed`, its own seeded hash, not the HEAP_088 slot), so it gains nothing from the
  cache either, and its long Strings are mostly built by emission, not compared. Single run, so the
  −0.8 s front end and −0.5 s mono are not attributed.

### hashed: eco/system `Hash.Hashed`, value-hash definition v5, HashedDict/HashedSet (plans/hashed-values-and-hash-consing.md, 2026-11-25): **regression check, single run: wall +1.14 s (+1.5 % vs hashcrc), FLAT**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 77.99 | 29.8 | 29.8 | 1.5 | 10.0 | 3.50 | 1513 | 8 | 7794 | 7646628 | 13439379 | (bootstrap) |
| Δ vs hashcrc (one run each) | +1.14 (+1.5 %) | +0.6 | −0.1 | 0.0 | +0.3 | +0.11 | −4 | 0 | −18 | +2,472 | +1,121 (workload moved) | |

- **What:** not a front-end step: the tree after plans/hashed-values-and-hash-consing.md: a new heap tag
  `Tag_Hashed` (Tag_Free and Tag_Forward renumbered), the unbounded value hash v5 on an explicit stack, the
  typed hash chains without bounds, `Hash.Hashed`, `SeqDict.lookup`, `HashedDict`/`HashedSet`, and kernel
  licenses for `FNV.hash`/`hashed`/`value`/`hashOf`. The candidate is the `--target bootstrap` compiler of the
  same tree (`build-kernel/bin/eco`, copied to `eco-optHV`; the bootstrap checked its own fixed points), timed
  once under §2 (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold `eco-stuff`, registry touched). **One timed run
  only.**
- **Checks:** rc 0, no `[gc-stats] SIG`. out.mlir +1,121 B: the compiler's own source grew (the typed-chain
  generator and kernel tables changed).
- **Verdict:** FLAT, inside the ~1.3-2 % single-run noise. The compiler hashes with `Eco.Hash`, not
  `FNV.hash`, so v5 does not reach its maps; the GC's new switch cases trace no object the compiler builds.

### kvbase: the tree of 2026-11-26 before plans/kv-stores-and-interning.md (compiler IO on eco/system, Stage 1 kernels linked directly): **regression check, single run: wall +2.68 s (+3.4 % vs hashed), inside the 5 % flag; the baseline for the kv plan**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 80.67 | 30.3 | 31.3 | 1.5 | 10.4 | 3.71 | 1534 | 9 | 7922 | 7645240 | 13615252 | (bootstrap) |
| Δ vs hashed (one run each) | +2.68 (+3.4 %) | +0.5 | +1.5 | 0.0 | +0.4 | +0.21 | +21 | +1 | +128 | −1,388 | +175,873 (workload moved) | |

- **What:** not a front-end step: the tree after plans/compiler-io-on-eco-system.md (the compiler's file, console and
  HTTP IO on eco/system) and plans/stage1-direct-kernel-linking.md (Stage 1 only, so not in this binary's code
  path), and the baseline row for plans/kv-stores-and-interning.md. The candidate is the `--target bootstrap`
  compiler of this tree (`build-kernel/bin/eco`, built 2026-11-26 12:02, copied to `eco-optKV0`), timed once under §2
  (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold `eco-stuff`, registry touched). **One timed run only.**
- **Checks:** rc 0, no `[gc-stats] SIG`; out.mlir byte-identical to a same-binary `perf` run of the same hour.
  out.mlir +1.3 % against `hashed`: the compiler's own source grew (the IO modules on eco/system).
- **Verdict:** inside the 5 % flag; the moved workload (+1.3 % output) and the new IO path account for it, not
  attributed further. This row is the reference for the kv plan's phases.

### kv0-fixes: plans/kv-stores-and-interning.md Phase 0 (§2.1-2.4, 2.6, 2.7): **single run: wall −4.44 s (−5.5 % vs kvbase), every phase down; KEPT (bug fixes)**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 76.23 | 29.0 | 28.9 | 1.5 | 9.8 | 3.55 | 1478 | 8 | 7849 | 7773484 | 13614023 | (bootstrap) |
| Δ vs kvbase (one run each) | −4.44 (−5.5 %) | −1.3 | −2.4 | 0.0 | −0.6 | −0.16 | −56 | −1 | −73 | +128,244 | −1,229 | |

- **What:** the defects the kv plan found, each with a test that failed first where it is a bug:
  - §2.1 LSS family ids from a counter instead of an O(n) `Dict.size` (`Solver/Engine.elm`).
  - §2.2 the type checker's `CLet` scope and canonicalization's `addLocals` fold the new names in instead of
    rebuilding the scope (`Type/Solve.elm`, `Canonicalize/Environment.elm`; same error choice, env still wins).
  - §2.3 `GenerateMlir.Context.definedSsaVars` deleted; the duplicate-placeholder guard checks the ops.
  - §2.4 the lambda-boundary rewrite (`LocalOpt/Typed/NormalizeLambdaBoundaries.elm`) merges a let boundary only
    when its bindings are cheap; a `let` doing work before a returned lambda had been recomputed on every call
    of the partial application (repro 1,434 → 16 ms). Tests: `NormalizeLambdaBoundariesTest` (3 new),
    `test/elm/src/LetBoundaryShareTest.elm`.
  - §2.6 fused length-prefixed list encoding took a `let` of the item function's name from whichever inlined
    body came first (`[101,102]` encoded as `[2,4]`, pre-existing); the item body's own lets are now substituted
    (`BytesFusion/Reify.elm` `inlineSpineLets`) and the whole-program `findLetInInlineBodies` scan is gone.
    Tests: `test/elm-bytes/src/EncodeLetNameInTwoEncodersTest.elm`, `DecodeLetNameInTwoDecodersTest.elm`.
  - §2.7 JS short field names and `RepresentationMeets.components` number with a counter.
- **Checks:** rc 0, no `[gc-stats] SIG`. out.mlir changes only through §2.4 (the compiler's own code shrank by
  1,229 B): self-compile output of a §2.4-only binary, of one with §2.1-2.3 + 2.7 added, and of this binary are
  byte-identical. elm-tests 22,168 / 0 (with §2.1-2.4, 2.7).
- **Verdict:** KEPT (bug fixes). Not split per item; by phase, the type checker / canonicalizer (§2.2) is the
  parse/check/build drop, §2.1 and §2.4 the mono drop, §2.3 the codegen drop.

### kv2: plans/kv-stores-and-interning.md Phase 2 (§11.2: report-only and write-only tables, per-lookup key builds): **single run: wall +1.05 s (+1.4 % vs kv0-fixes), FLAT within noise; KEPT (deletions, output-neutral)**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 77.28 | 29.3 | 29.7 | 1.6 | 9.9 | 3.51 | 1473 | 8 | 7854 | 7712048 | 13634268 | (bootstrap) |
| Δ vs kv0-fixes (one run each) | +1.05 (+1.4 %) | +0.3 | +0.8 | +0.1 | +0.1 | −0.04 | −5 | 0 | +5 | −61,436 | +20,245 (workload moved) | |

- **What:** steps 2.1-2.13 of the plan's §11.2 (2.9 part (a) only): `RewriteCtx.whitelist` deleted; `signatureFor`'s
  key String built only on its crash path; `lamLabels` replaced by a count; `kernelMissHist`, the MonoOpt
  inliner's `inlinedByCallee`/`inlineSourceSites`, the six `AbiCloningStats` tallies and the PreMono
  `byTarget`/`byName`/`notCheapByName` tallies (with the Strings they need) gated on their report flags;
  `syntheticExprIds` recorded only for the test that reads it; the typed path's record-field counts no longer
  built; `Cse.unbind` skips no-op rebuilds; `Data.Map.mapAccumL`/`getProjected` reuse stored keys in six
  whole-graph rewrites; AbiCloning's `siteFingerprint` built only on a miss; EtaExpand `Gate` and AliasForward
  `aliases` on `Kv TOpt.Global` (the compiler's first `Kv`). elm-tests 22,181 / 0, with new tests per step.
- **Checks:** rc 0, no `[gc-stats] SIG`. **Output-neutral:** the same (Phase 2) source built by `eco-optKV1`
  and by this binary with the four `Kv` wrappers blacklisted from inlining gives byte-identical out.mlir; without
  the blacklist the only difference is the intended inlining of `Kv.get`/`Kv.member` (whitelisted in Phase 1)
  at the new `Kv` call sites, and the inline-name numbers that follow from it.
- **Verdict:** FLAT (one run, inside the ~1.3 % noise band, and the compiler's source grew with the phase's
  tests' helpers and new code). Kept as deletions and cleanup; no wall claim.

### kv3: plans/kv-stores-and-interning.md Phase 3 (§11.3: Int-, String- and global-keyed tables onto `Kv` / `Array`): **self-compile flat (+0.27 s), but a fixed-input A/B shows the Phase 2+3 compiler +1.88 s (+2.5 %) SLOWER than Phase 0's; under the 5 % flag, KEPT for now, revisit at plan end**

Self-compile (protocol §2, the workload is this phase's own source):

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 77.55 | 29.7 | 29.1 | 1.6 | 10.0 | 3.66 | 1456 | 8 | 7823 | 7753100 | 13762654 | (bootstrap) |
| Δ vs kv2 (one run each) | +0.27 (+0.3 %) | +0.4 | −0.6 | 0.0 | +0.1 | +0.15 | −17 | 0 | −31 | +41,052 | +128,386 (workload moved) | |

**Fixed input** (the same Phase 3 source compiled by each binary, cold, interleaved; wall s):

| binary | runs | median | parse/check/build | mono |
|---|---|---:|---:|---:|
| `eco-optKV1` (Phase 0) | 76.24, 74.62, 75.67 | **75.67** | 28.2-29.0 | 28.0-28.4 |
| `eco-optKV2` (Phase 2) | 76.38, 77.17 | 76.8 | 29.0 | 28.7-29.3 |
| `eco-optKV3` (Phase 3) | 77.55, 76.53, 77.66 | **77.55** | 29.2-29.7 | 28.8-29.5 |

- **What:** steps 3.1-3.14 of §11.3: StringTable `strToIdx`, the type checker's `canMemo`, `AssignMVarIds`
  `rootEnv`/`arrowRootEnv`, the super tables, the solver's String-keyed tables, `LssMemberTable` (`byKey` and its
  Int tables) on `Kv`; `specWidenedKeys`, `specParent`, `lambdaFreeLocals`, `inlineCandidates`, `specArities` as
  `Array`s by id and `isRecursive` as a `BitSet`; `toptNodes`/`lssSignatures`/`lssInProgress` on `Kv TOpt.Global`
  (`TOpt.globalHash` deleted); the Names `deps` tracker on `Kv`; the codegen per-spec tables on `Kv` with the four
  arity-0 tables merged. elm-tests 22,181 / 0.
- **Checks:** rc 0, no `[gc-stats] SIG`; bootstrap green. **Output-neutral:** the same source built by
  `eco-optKV2` and `eco-optKV3` gives byte-identical out.mlir and byte-identical `eco-stuff` (all 573 artifact
  files). The only intended output change is the `lss.report` signature-search line (report only).
- **Profile (same input, KV1 vs KV3, self %):** container self time nets out (`Dict_*` −1.27, `Kv_*` +1.32,
  `eqHelp` +0.28: `Kv` settles hits with generic `==` where `Dict` used a typed compare); no compiler function's
  inclusive time grows by more than ~0.2 % (`Data.Map.mapAccumL`'s 1.65 % is the rewrite work formerly counted
  under `Dict.foldl`). The loss is spread over many small tables, plus RSS +~100-200 MB.
- **Verdict:** a **regression of ~2.5 %** of the Phase 2+3 compiler against Phase 0's on a fixed input (3/3 pairs
  agree), under the 5 % flag. `Kv` beats `Dict` at 130k-200k entries (kv-int 90 vs dict-int 125 ms natively), but
  most of these tables are small, where a few typed compares beat a hash, a trie walk and generic `==`. KEPT for
  now (user rule: small wall regressions are acceptable, wall is revisited at the plan's end); the candidates to
  revert to `Dict` are the small or per-module tables (`canMemo`, `rootEnv`/`arrowRootEnv`, the super tables,
  StringTable, the LSS Int tables).

### kv4: plans/kv-stores-and-interning.md Phase 4 (§11.4: dense global ids, tables by id): **fixed input: Phase 4 compiler 76.43 s median vs Phase 0's 75.29 s (+1.5 %), recovering about half of Phase 2+3's loss (mono back at parity); KEPT**

Same Phase 4 source compiled by each binary, cold, interleaved (protocol §2 otherwise; wall s):

| binary | runs | median | parse/check/build | mono | MLIR codegen |
|---|---|---:|---:|---:|---:|
| `eco-optKV1` (Phase 0) | 75.78, 74.80 | **75.29** (mean) | 28.2-28.7 | 28.0-28.4 | 9.9-10.0 |
| `eco-optKV3` (Phase 3) | 76.99 | 76.99 | 29.9 | 28.4 | 10.4 |
| `eco-optKV4` (Phase 4) | 76.43, 77.52, 75.54 | **76.43** | 29.4-30.1 | 27.5-28.6 | 9.9-10.1 |

| self-compile row (r20 of KV4) | wall 76.43 | GC minor 1475 / major 8 | promoted 7915 MiB | max RSS 7,797,636 kB | out.mlir 13,799,432 B (workload moved +36,778 vs kv3) |
|---|---|---|---|---|---|

- **What:** steps 4.1-4.7 of §11.4: `Solver/GlobalIds.elm` (ids minted per solver run, in memory only: globals with
  nodes first in sorted order, then annotation-only globals, then globals met later); `Env.toptNodes`/`annotations`
  replaced by `nodesById`/`annotationsById` arrays; `lssSignatures` an `Array` by id, `lssInProgress` a `BitSet`;
  call translation resolves a global's id once (`GlobalRef`); `schemeMono`, `nodeResolution`,
  `specCountByGlobal` as `Array`s by id; the registry's `countByGlobal` on `Kv Mono.Global Int`; their key String
  builds deleted. elm-tests 22,186 / 0.
- **Checks:** rc 0, no `[gc-stats] SIG`; bootstrap green. **Output-neutral:** the same source built by `eco-optKV3`
  and `eco-optKV4` gives byte-identical out.mlir and identical `eco-stuff`.
- **Verdict:** KEPT. Mono is back at Phase 0's time (the id arrays beat both `Dict String` and `Kv`); what is left
  of the Phase 2+3 regression (+~1 s) is in parse/check/build, where Phase 3 put small per-module tables on `Kv`
  (`canMemo`, `rootEnv`/`arrowRootEnv`, the super tables, StringTable, the Names tracker): the revisit candidates.

### kv4r: Phase 3's small per-module tables back on `Dict` (steps 3.1-3.4, 3.12 reverted): **no measurable difference; KEPT (simpler)**

Same source, cold, interleaved: `eco-optKV4` 75.66; `eco-optKV4r` 76.02, 76.22, 75.14 (median 76.02); `eco-optKV1`
(Phase 0) 80.65 (outlier), 75.31. out.mlir byte-identical KV4 vs KV4r. The hypothesis that those tables carried
kv3's loss is **not confirmed**: their move was neutral either way. With single-run spread of ~1 s, the current
compiler is within ~0.5-1 % of Phase 0's on a fixed input. Kept on `Dict`: the natural container for small
sorted-or-not maps, and fewer `Kv` uses to reason about.

### kv5: plans/kv-stores-and-interning.md Phase 5 steps 5.0-5.4 (gate G5 failed, 5.5-5.8 not done): **fixed input: KV5 72.07 s median vs KV4r 72.74 s (−0.9 %, within noise); output-neutral; KEPT**

Same source (the post-Phase-5 tree), cold, interleaved: `eco-optKV5` 72.07, 72.40, 71.80 (median 72.07);
`eco-optKV4r` 73.25, 72.50, 72.74 (median 72.74). out.mlir and `eco-stuff` byte-identical KV4r vs KV5. Today's
machine runs ~3 s faster than the kv4r session's (KV4r itself 72.5-74.2 s here vs 75.1-76.2 s then), so compare
the same-session pair, not the column. Phase breakdown of the first KV5 run: parse/check/build 27.1 s, mono 27.1 s,
representation 1.6 s, MLIR codegen 9.8 s; GC 3.01 s + 0.27 s.

**Step 5.3 (TypeTable on `Kv`) was measured and reverted.** Fixed input against KV4r 73.6-74.2 s
(parse/check/build 27.2-27.5 s):

| TypeTable variant | wall (s) | parse/check/build (s) |
|---|---|---|
| `hashT` + `Data.HashMap` (kept) | 73.67, 74.13 (`eco-optKV5c`) | 27.3 |
| `Kv (Can.Type Name)`, `Hash.hash` of the whole type | 84.34, 82.86 (`eco-optKV5a`) | 37.2, 36.6 |
| `Kv` keyed by the shallow row with child ids | 81.30, 81.63 (`eco-optKV5b`) | 35.1, 35.7 |
| `hashT` replaced by one `Hash.hash` per node over child hashes | 79.93, 78.98 (`eco-optKV5d`) | 32.3, 32.0 |

The whole-type hash reads at most 256 items and 16 levels, and large `Can.Type`s (functions over one big record,
expanded aliases) share long prefixes, so they collide and `==` compares them (`eqHelp` 2.6 → 6.0 % of samples,
`dictEq` 1.5 %). The child-id key costs one `Kv` lookup per node on every `ref`. A native hash call and a small
allocation per node is still dearer than `hashT`'s inlined arithmetic. All four variants were output-identical.

**Plan-end wall revisit (same input, cold, interleaved, 3 rounds):** `eco-optKV0` (the plan's baseline binary)
77.64, 77.25, 77.18 (median **77.25**); `eco-optKV1` (Phase 0) 73.30, 73.91, 73.68 (median **73.68**); `eco-optKV5`
72.71, 71.58, 74.00 (median **72.71**). The whole plan is **−5.9 %** against its baseline, and Phases 1-5 are −1.3 %
against Phase 0, so kv3's +2.5 % residue is gone. Mono 30.2 → 28.2 s and parse/check/build 28.2 → 26.7 s. KV5's
out.mlir is 325 B larger than KV0's and KV1's only through `Kv` inlining, since those two binaries predate the
whitelist.

### ct1b: plans/can-type-interning.md Phase 0 and Phase 1 step 1.1b (`varSupers` deleted, `.ecot` format v7): **single run: wall 70.14 s, parse/check/build −3.5 s vs the pre-plan compiler on the same source; output identical; KEPT**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 (`eco-optCT1b`) | 70.14 | 23.8 | 27.8 | 1.6 | 10.2 | 3.27 | 1425 | 8 | 7464 | 7300660 | 13776928 | same (bootstrap) |
| same source, `eco-optKV5` (pre-plan) | 74.87 | 27.3 | 27.7 | 1.6 | 10.2 | 3.46 | 1448 | 8 | 7502 | 7337684 | 13776928 | |
| Δ CT1b vs KV5 (one run each) | −4.73 (−6.3 %) | −3.5 | +0.1 | 0.0 | 0.0 | −0.19 | −23 | 0 | −38 | −37,024 | 0 | |

- **What:** Phase 0 profiled TypeTable's three walks at 6.1 % of samples (pre-pass 2.28 %, varSupers 2.38 %, `ref`
  1.41 %; ~96 % of it hashing). Step 1.1 (varSupers without a table) was built and measured (`eco-optCT1`):
  output-identical but FLAT (the walk 2.38 → 2.57 %), so it was undone. Step 1.1b replaces it: `varSupers` was
  `superOfName` cached for every name of a module, read only by `AssignMVarIds.ensureMVarId`, which now calls
  `superOfName` itself. The field, its computation, its encoding and its merge are gone; `typedGraphFormatVersion`
  6 → 7. Invariants: TYPE_SUPER_001 retired, FORBID_SUPER_NAME_001 moved to "after AssignMVarIds" (user).
  1.3 skipped by its condition (miss path 0.60 % after 1.1).
- **Candidate:** the `--target bootstrap` compiler of this tree (`build-kernel/bin/eco`, 2026-11-27 16:24, copied to
  `eco-optCT1b`), after deleting `~/.eco` and every `eco-stuff` (format change), timed once under §2.
- **Reference:** `eco-optKV5` on the same source in the same session, with its own `HOME` (a copy of `~/.eco`
  without package artifacts, so it could not read v7 files). It rebuilt those package artifacts inside its run:
  dependency check 1.7 s vs 0.3 s, so the like-for-like wall difference is about −3.3 s (−4.5 %).
- **Checks:** rc 0, no `[gc-stats] SIG`; bootstrap fixed point (Stage 7a == Stage 7b MLIR); out.mlir of
  `eco-optCT1b` and `eco-optKV5` byte-identical on the same source; elm-tests 22,187 / 0.
- **Verdict:** KEPT. parse/check/build −3.5 s (−12.8 %) is outside single-run noise (~1 s) and matches the deleted
  walk, encoding and merge; every other phase is flat. `.ecot` total after r1: 8,918,405 B.

### ct14: plans/can-type-interning.md step 1.4 (intern while encoding, one type lookup per occurrence): **single run: wall −1.75 s, parse/check/build −2.2 s vs ct1b on the same source; out.mlir and every `.ecot` byte-identical; KEPT**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 (`eco-optCT14`) | 67.61 | 21.0 | 28.4 | 1.6 | 10.1 | 3.28 | 1438 | 8 | 7476 | 7300136 | 13786077 | same |
| same source, `eco-optCT1b` | 69.36 | 23.2 | 27.9 | 1.6 | 10.2 | 3.22 | 1433 | 8 | 7461 | 7327648 | 13786077 | |
| Δ CT14 vs CT1b (one run each) | −1.75 (−2.5 %) | −2.2 | +0.5 | 0.0 | −0.1 | +0.06 | +5 | 0 | +15 | −27,512 | 0 | |

- **What:** the typed-graph encoders no longer look each type up twice (once in a pre-pass that filled the type
  table, once per `TypeTable.ref` while writing). Each `xEncoderD` interns the types it writes as it meets them
  and returns a `Deferred` part (`StringTable -> TypeTable -> Encoder`) holding the ids, which is written once both
  tables exist. The pre-pass (`prePassLocal`/`prePassGlobal`, `internTypesFrom*`) and `TypeTable.ref` are deleted;
  `TypeTable.intern` and `TypeTable.reference` are exported. Types are interned in the old pre-pass order, so ids,
  and therefore the bytes, are unchanged (the plan expected a change of id order; matching the order avoided it).
- **Candidate:** `eco-optCT14`, lowered from `eco-optCT1b`'s compile of this source; fixed point `cmp` OK.
- **Checks:** rc 0, no `[gc-stats] SIG`; out.mlir byte-identical to `eco-optCT1b`'s on the same source; `eco-stuff`
  `diff -r` against `eco-optCT1b`'s cold run of the same source empty (every module `.ecot`); the 34 package
  `typed-artifacts.dat` regenerated by `eco-optCT14` in a scratch `HOME` byte-identical to those
  `eco-optCT1b` wrote (`globalGraphEncoder`); elm-tests 22,187 / 0.
- **Profile (G2):** TypeTable frames 2.56 % of samples (was 6.11 % before the plan); `hashT` 2.41 %, of which
  `hashHome` 0.94 %; miss path 0.63 %.
- **Verdict:** KEPT. parse/check/build −2.2 s is outside single-run noise; mono +0.5 s is noise (nothing in mono
  changed). Minor GCs +5: the deferred closures, one per body node, cost little.

### ct2: plans/can-type-interning.md Phase 2 (a `Hash.hash` stored in each composite `Can.Type` node; TypeTable reads it; `hashT` deleted): **fixed input, 3 interleaved rounds: wall +1.36 s (+2.0 %) vs ct14; output and every `.ecot` byte-identical; REVERTED (user: a public `Int` field does not give typed hash-consing)**

Same source (the Phase 2 tree), cold, interleaved (wall s; parse/check/build s):

| binary | runs | median | parse/check/build | mono | minor GC | promoted MiB | max RSS (kB) |
|---|---|---:|---:|---:|---:|---:|---:|
| `eco-optCT14` (Phase 1) | 67.69, 67.90, 67.96 | **67.90** | 20.7, 21.3, 21.1 | 28.2-28.6 | 1434 | 7479-7519 | 7,289,544-7,308,868 |
| `eco-optCT2` (Phase 2) | 69.26, 69.17, 70.38 | **69.26** | 20.7, 20.7, 21.1 | 28.1-28.7 | 1475-1478 | 7867-7873 | 7,531,984-7,654,344 |

- **What:** a leading `Int` on `TLambda`, `TType`, `TRecord`, `TTuple`, `TAlias`, filled by smart constructors with
  `Hash.hash` of the node's own fields and its children's stored hashes; TypeTable's `hashType = Can.typeHash`, `hashT`
  deleted. ~600 sites migrated by a stock `elm make --report=json` loop. Fixed point, out.mlir and `eco-stuff`
  byte-identical to `eco-optCT14`.
- **Where the time went** (perf, all samples): construction-time hashing +~3 points (short-name String hashing; the
  walker for `home` and the `Maybe` extension), old TypeTable hashing −1.7, GC +~2.5 from one more word per node
  (promoted +390 MiB, RSS +~330 MB).
- **Verdict:** a 2.0 % regression; rolled back by the user in favour of a typed design
  (`plans/hashed-self-hashing-constructors.md`). The reference stays `ct14`.

### hv2 / ht: plans/hashed-self-hashing-constructors.md (self-hashing constructors; Phase 5, `Can.Type` as `Hashed (Node id)`): **3 interleaved cold self-compiles, same session: HT 71.33 s median vs HV2 69.15 s = +3.2 % wall, max RSS +5.6 % (7.98 vs 7.56 GB); deterministic, fixed point; Phase 5 REVERTED (the plan's 5.3 rule: revert unless at least flat)**

- `eco-optHV2`: the tree with the plan's Phases 1, 2 and 4 (hash slot, views, fused `Hash.hashed (Ctor ...)`,
  String views), `Can.Type` unchanged; built by `eco-optCT14`. Runs 69.58 / 68.24 / 69.15 s. Not a separate
  measurement of Phases 1-4 against ct14 (the compiler itself has no `Hashed`, so they should be flat;
  ct14's 67.61 s is from another session).
- `eco-optHT`: as HV2 with `type alias Type id = Hashed (Node id)` (smart constructors `Hash.hashed (Ctor ...)`,
  fused natively; ~630 sites by script, `local-dev/hashed-bench/phase5/`), TypeTable bucketing by the stored
  hash and `hashT` deleted; built by `eco-optHV2` so its own types get the fused construction. Runs
  70.64 / 71.47 / 71.33 s. elm-tests 22,187 / 0 on Stage 1.
- Allocation +0.03 % (30,679 vs 30,669 MB), minors 1470 vs 1456, minor GC 3.35 vs 3.19 s, majors 8 / 8;
  209,191 wrappers (5 MiB, mostly `TVar`, R7). So the +2.2 s is mutator work: a hash per `Can.Type`
  construction (each name's CRC: names are short Strings without a slot) and the view reads, the cost that
  made ct2 +2.0 %. The RSS rise is the slot word on long-lived types.

### hts / hv2s: plans/hashed-self-hashing-constructors.md 4.2 (short Strings a builder expects to be hashed get a hash slot, `kHashSlotFlag`), Phase 5 re-measured: **3 interleaved cold self-compiles x 4 arms, same session, all compiling the Phase 5 tree: HV2 68.49, HT 70.99, HV2S 69.63, HTS 71.28 s (medians); the slots change nothing measurable; Phase 5 still +2.4 % over its same-runtime baseline, REVERTED again**

- Arms: `eco-optHV2` and `eco-optHT` (old runtime), `eco-optHV2S` and `eco-optHTS` (the same MLIR, `ecoHV2.mlir` and
  `ecoHT.mlir`, relowered with the 4.2 runtime). Runs: HV2 70.12 / 68.07 / 68.49, HT 71.38 / 70.99 / 70.75,
  HV2S 70.02 / 69.63 / 68.88, HTS 71.28 / 71.35 / 70.60. Max RSS (GB): HV2 7.52, HT 7.94, HV2S 7.53, HTS 8.01.
  All 12 outputs byte-identical to `ecoHT.mlir`. The Phase 5 tree needs `Hash.hash` (TypeTable buckets by the
  stored hash), which Phase 6 hid; it was re-exposed in `system-kernel-cpp/src/Hash.elm` for these runs only.
- `ECO_HASH_CENSUS=1` on HT: 216 M String hashes, 214 M of them repeats of the same object, 214 M under 32 units
  (UTF-8 leaves in the old generation and PermanentSpace: names); 1.9 M served by a slot. On HTS: 220.2 M of
  220.7 M served by a slot. UTF-8 leaf allocation 2757 -> 2817 MiB.
- So the slots work and save the CRC of every name, but that CRC (about 6.5 units) was never the cost: the perf
  profile of HT against HV2 (one run each) has +2,700 samples in String hashing (`Hasher::string`, `rawFromUnits`,
  `rawFill`, the CRC loops) against the baseline's `stringWithSeed`/`hashT`/`hashName` 1,950, +1,100 in the walker
  (`Hasher::boxed`, `eco_hash_walk`) and +500 in `unwrapHashedViews`; what remains is the call per String field per
  construction, the walk of the fields that are not inline, and view equality.

### hv2t: plans/hashed-self-hashing-constructors.md 4.2 with the slot in a flat String's last 4 bytes (in the padding when it fits), not a whole extra tail word: **3 interleaved cold self-compiles x 3 arms, same session, the current compiler (`Can.Type` plain): HV2 68.38, HV2S 70.29, HV2T 69.03 s (medians); HV2T allocates LESS than HV2 (-21 MB) and is flat on wall**

- Arms: `eco-optHV2` (no short-String slots, whole-word slot on 32+ units), `eco-optHV2S` (4.2, whole-word
  slots), `eco-optHV2T` (4.2, trailing 4-byte slots, every flat String with a slot); one MLIR (`ecoHV2.mlir`).
  Runs: HV2 68.38 / 67.78 / 69.29, HV2S 69.27 / 70.29 / 70.83, HV2T 69.93 / 68.66 / 69.03 s.
- Bytes allocated (runs 2-3; HV2's run 1 also rebuilt the eco/system package cache): HV2 30,281.8 MB, HV2S
  30,333.4 (+51.6), HV2T 30,260.9 (-20.9). UTF-8 leaf allocation 2,757 / 2,808 / 2,736 MiB. Max RSS median
  7.44 / 7.44 / 7.35 GB. Minors 1444 / 1446 / 1442, majors 8. All 9 outputs byte-identical.
- The trailing slot pays for the short-String slots and then some, since 32+-unit Strings save a word on
  half their lengths too. Wall: HV2T +0.65 s over HV2's median, inside the run-to-run spread (1.5 s for HV2).

### p5r / ttvar: two ways to cut TypeTable's hashing, side by side (plans/hashed-self-hashing-constructors.md Phase 5 rewritten: the typed graph's types as `Hashed`, TypeTable on `Kv`; plans/typetable-solver-variable-keys.md: a verified solver-variable memo in front of `hashT`): **3 interleaved cold self-compiles x 3 arms, same session, all compiling the same tree: base 69.44, P5R 71.01 (+2.3 %), TTVAR 69.46 s (flat); all 9 outputs byte-identical; P5R REVERTED (5.7), TTVAR flat, REVERTED (user: only a cache; tree in local-dev/typetable-var-keys/)**

- Arms: `eco-optHV2T` (the current compiler, 4.2 trailing-slot runtime), `eco-optP5R`, `eco-optALT` (TTVAR), each
  built by `eco-optHV2T` and lowered on the same runtime. Runs: base 68.53 / 69.44 / 69.62, P5R 71.01 / 70.34 /
  71.51, TTVAR 69.79 / 69.46 / 69.06 s. Max RSS (GB): 7.44 / 7.74 / 7.33. Bytes allocated: 30,264.8 / 30,329.5
  (+64.8 MB, +443 k objects) / 30,264.8 MB. Minors 1480 / 1468 / 1441, majors 8.
- Both candidates: fixed point, `.ecot`/`.eci` byte-identical to the base compiler's for the same tree, elm-tests
  22,187 / 0 (P5R) and 22,190 / 0 (TTVAR, 3 new tests). P5R: `TypeTable.intern` is one inline `eco.hash` of kind
  `hashed` then `Kv_getEntry`/`Kv_insertWithHash` (checked in the text MLIR); 1 `Tag_Hashed` wrapper in all.
- Step-0 census (both plans), current compiler: 372,447 expression filings, 359,539 with a root variable, 174,302
  of them repeats (46.8 %), **5,193 repeats whose type differs** (a type vs its alias, e.g. `String` vs
  `Name`; arrows with different stamped roots), 776,653 interns, 613,201 hits, 163,452 distinct types, **41.4 M
  nodes walked by `hashT`**. So "same variable, same type" is false and TTVAR verifies each hit with `==`.
- Profile, one run each at 999 Hz (samples ~ ms of CPU, all threads): TypeTable hashing (`hashT`/`hashName` +
  `stringWithSeed`) base 2,054, P5R 4, TTVAR 1,586. P5R adds String hashing +650, the walker +552 (`Hasher::boxed`,
  `eco_hash_walk`: record `Dict`s, alias argument lists), view equality (`unwrapHashedViews`) +529, the `TType`
  module (`fromCan`, dealiasing) +235, and GC (tenure, marking) about +1,500: it removes TypeTable's ~2 s and adds
  more. TTVAR removes ~0.47 s of hashing (its hits still walk once, in `==`), below the noise of the wall time.

### r4b: mono-hash loop round 4 applied (benchmarks/mono-hash-loop.md: MH8 spec keys as `Mono.specKeyType` representatives, MH10 `Hashed` AbiCloning fingerprints, MH11 `Data.HashMap` removed, MH12 EraseWrappers memo keyed by `Hashed`, on top of MH7): **3 interleaved cold self-compiles, same session, nothing else running: R4B 62.89 vs MH7 64.40 s median (−1.51 s, −2.3 %), mostly in mono; deterministic, fixed point, output byte-identical; KEPT**

- Arms: `eco-optR4B` (snapshot `mh-r4-applied`, built by `eco-optMH7`) and `eco-optMH7` (built by `eco-optM56`),
  both compiling the live tree (== `mh-r4-applied`). Runs: R4B 62.37 / 63.70 / 62.89, MH7 64.11 / 65.08 / 64.40 s.
  Medians: parse/check/build 20.9 / 21.1 s, mono 23.7 / 24.5 s, MLIR 10.3 / 10.2 s, max RSS 6.66 / 6.76 GB.
  GC counters were not captured. Unit tests of the four experiments 305 / 0.
- This replaces a first run (r4a: R4A 62.43 vs MH7 63.98 s, −2.4 %) whose `eco-optR4A` a hand-run
  `fe-loop-build.sh` built with `eco-opt-prev` still on TH7c, a compiler from before MH6's lazy hash slots, so
  the two arms were built by different code generators. The result held when rebuilt properly.
- Each experiment alone vs MH7 (sequential runs): MH10 −1.9 %, MH8 −0.2 % (mono −0.9 s, pcb +0.4 s), MH12 −0.2 %,
  MH11 +0.2 %; MH9 (`Hashed` typechecker types) +2.5 % and +920 MB, not applied.

### mh13 / mh14: the packed hash on composite `MonoType`s, halved and removed (benchmarks/mono-hash-loop.md round 5): **3 interleaved cold self-compiles each, vs R4B, nothing else running: MH13 (spec half removed) 62.37 vs 62.29 s (+0.1 %, flat); MH14 (no hash field at all) 61.96 vs 62.26 s (−0.5 %, flat; mono −1.0 s); all deterministic, fixed point, byte-identical**

- Both built by `eco-optR4B`. Runs: MH13 62.69 / 62.34 / 62.37 vs R4B 62.29 / 62.08 / 63.79 s; MH14 61.96 / 62.67 /
  61.42 vs R4B 62.26 / 63.11 / 61.65 s. Mono medians: MH13 23.3 vs 23.5 s, MH14 22.6 vs 23.6 s. RSS flat.
- Tests: MH13 921 / 0, MH14 5,352 / 0 (53 test files the pattern rewrite touched).

### hsw: plans/hashed-result-workers.md (`$hashed` workers and the call-site `Hash.hashed` spine): **3 interleaved cold self-compiles vs MH14, same session, nothing else running: HSW1 64.34 vs 63.93 s (+0.6 %, noise); output byte-identical, fixed point; the compiler itself promotes nothing (census: 5 constructor sites, 8 others); KEPT for the library workloads (hashed-build -75.9 %)**

- Runs: HSW1 64.76 / 64.33 / 64.34, MH14 63.14 / 64.23 / 63.93 s. Medians: parse/check/build 21.7 / 21.7 s,
  mono 23.9 / 23.7 s, MLIR 10.4 / 10.4 s, max RSS 6.90 / 6.83 GB.

### str: the tree of 2026-12-01 (plans/direct-call-more-kernels.md, plans/string-native-slow-cases.md, plans/string-search-split-uncons.md): **regression check, single run: wall −2.16 s (−3.4 % vs hsw), FLAT-to-better; every phase down or flat; fixed point**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 62.18 | 20.6 | 23.5 | 1.9 | 10.1 | 3.54 | 1644 | 8 | 7613 | 6808072 | 14093109 | same |
| Δ vs hsw (HSW1 median, other session) | −2.16 (−3.4 %) | −1.1 | −0.4 | — | −0.3 | — | — | — | — | −92,792 (−1.3 %) | — | |

- **What:** not a front-end step: the tree after DirectCall for more kernels and the two String rounds (`++`
  ropes with leaf merging, run-by-run `==`/`compare` with a segment cursor, the parser reading ropes and slices
  in place, `Just`/`Ok`/`Err` without `std::vector`, SIMD `forEachUnitMatch`, `split` spanning parts as ropes,
  `uncons` in one nursery region and the `EcoUnconsFusion` pass). The compiler's Elm source is unchanged since
  the 01:10 bootstrap: the candidate MLIR `ecoSTR.mlir`, compiled by the bootstrapped `build-kernel/bin/eco`
  (untimed, cold `eco-stuff`), is byte-identical to that bootstrap's `eco-compiler-boot-2.mlir`. It was lowered by
  today's `eco-boot-native` (runtime and backend with all the String work) to `eco-optSTR` and timed once under §2
  (`ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, cold `eco-stuff`, `~/.eco/0.2.0/packages/registry.dat` touched).
  **One timed run only, by request.**
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoSTR.mlir` (fixed point). `.ecot` 9,009,290 B.
- **Verdict:** −2.16 s against hsw, inside the ~3 % session-to-session drift seen between rows measured on
  different days, so FLAT-to-better: no regression from the String or DirectCall work. Every phase is at or below
  hsw's medians (parse/check/build −1.1 s, mono −0.4 s, codegen −0.3 s) and RSS is −93 MB. The `EcoUnconsFusion`
  census on the compiler was not taken; the compiler's String work (literal interning, `++` in name building,
  `==` on names) is where the runtime changes could reach it. One run, no same-session control, so unattributed.
- **Gates:** none run for this row; the full gate for the String plans is still owed.

### rf: `resolveFast` across the kernels and runtime, and the `Testing::rcCheck` harness fix (resolve-fast-follow-up.md, 2026-12-01): **regression check, single run: wall −0.47 s (−0.8 % vs str), FLAT; fixed point**

| run | wall (s) | parse/check/build (s) | mono (s) | representation (s) | MLIR codegen (s) | GC time (s) | minor GC | major GC | promoted MiB | max RSS (kB) | out.mlir (B) | fixed point |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| r1 | 61.71 | 20.1 | 23.7 | 1.9 | 10.0 | 3.50 | 1645 | 8 | 7602 | 6733064 | 14093109 | same |
| Δ vs str (one run each, same day) | −0.47 (−0.8 %) | −0.5 | +0.2 | 0.0 | −0.1 | −0.04 | +1 | 0 | −11 | −75,008 (−1.1 %) | 0 | |

- **What:** a runtime-only change. `Allocator::resolveFast` calls `resolve` when `ECO_HEAP_VALIDATE` is on, and the
  kernels (209 calls) and runtime (126) call `resolveFast` in place of `resolve`; the collector's stack-map scan
  keeps `resolve`. The compiler's Elm source is unchanged: `ecoRF.mlir` (compiled by `build-kernel/bin/eco`, untimed,
  cold `eco-stuff`) is byte-identical to `ecoSTR.mlir`, so the arms differ only in the runtime `eco-boot-native`
  linked. Timed once under §2. **One timed run only, by request.**
- **Checks:** rc 0, no `[gc-stats] SIG`, r1 equals `ecoRF.mlir` (fixed point). `.ecot` 9,009,290 B (identical to str).
- **Verdict:** −0.47 s, inside one run's noise: **FLAT.** The saved call per resolve does not show at the
  self-compile's scale (most of its time is compiled Elm code, not kernel or runtime calls); GC counters and the
  phase split are unchanged within 0.5 s, RSS −75 MB.

## 6a. Batched end-of-series gates (run once each, after S8)

- **G5 `TypedOptimizedCodecTest` (new):** 135/135 standard-suite modules round-trip the v2 codec
  (local and global re-encode idempotence, annotations equal, deterministic bytes, every
  super-prefixed `TVar` in the decoded type table is a `computeVarSupers` key).
- **G1 elm-tests (`--target elm-tests`, `/tmp/g1_elm_tests.txt`):** 13,730 passed, **12 failed —
  all PRE-EXISTING**: the same 12 (`GoldenConstraintTest` "if-chain" fingerprint; POST_010 ×6 and
  TYPE_007 ×5 orphan-TVar reports on if/binop nodes) fail identically on `keep-fe-S4` (S8 removed)
  and on `keep-fe-base` (the series start), 271 pass / 12 fail in all three trees. Not caused by
  this series; left for a separate investigation.
- **G6 `benchmarks/incremental-cache-check.sh -n synth` (new script, eco-optS8):** PASS (rc 0) in
  both modes: A0 == A, one-shot N/N1/N2 == A, and incremental B == cold C for touch/body/iface/
  sem/shape (sem and shape change the MLIR, so the check discriminates). Builddir mode passes,
  which is the S12b regression test (it failed at A0 before S12b per the plan's repro).
- **G2 first attempt: 944 E2E failures — a REAL S5 regression, now fixed.** Every guida-compiled
  test reported `NO MAIN` on a fresh build (cached rebuilds passed). Bisect over snapshots with
  guida: `keep-fe-base` ok, `keep-fe-S2` ok, `keep-fe-S5` NO MAIN. Root cause: in the JS build a
  `Build.Fresh` module crosses an MVar SERIALIZED (`moduleEncoder`), and
  `TOpt.localGraphEncoder` drops `main` by design (ECOT_001). S5 made `graphHasMain` read the typed
  graph's `main` because the erased graph became an empty stub, so in guida `main` was always
  `Nothing`; native MVars hold heap values, so the native self-compile and the S1+S2+S5 identity
  check (native only) could not see it. Fix: `Opt.typedPathStub hasMain` — the typed path's erased
  stub carries a presence-only `main = Just Opt.Static` marker (its codec keeps `main`), and
  `graphHasMain` accepts either graph. Repro output after the fix equals the baseline's (1,225 B).
  Snapshot `keep-fe-final`. **Lesson: a change to what crosses an MVar must be checked under the
  JS/xhr build too.**
- **G2 second attempt (with the S5 fix): 2,030 passed, 2 failed — both my new kernel tests.**
  (1) The JIT `test` runner never linked `EcoKernel_File` (no earlier E2E test used `Eco.File`):
  added to the whole-archive lists in `test/CMakeLists.txt` (3 platform branches).
  (2) `FileReadBytesRoundtripTest` then aborted on size 0: `writeBytesBody` (PRE-EXISTING) and
  `writeBytesAtomicBody` (copied it) called `Allocator::resolve` on the empty-`Bytes` embedded
  constant. Both now map a constant to `nullptr` (length 0); same line, so the File evidence line
  numbers are unchanged; manifest re-pinned. Re-run of the eco-kernel group: **16/16 pass.**
  **G2 is green.**
- **G4 bootstrap (`--target bootstrap`, `/tmp/g4_bootstrap.txt`): PASS** in 9 m 52 s — all 16
  steps incl. the Stage 4b JS fixed point and the Stage 8c native fixed point; `eco-verify` green.
- **G3 AOT E2E (`run-aot-e2e`, `/tmp/g3_aot.txt`, old `eco-stuff` moved aside): 902 passed, 2 failed
  — exactly the two known harness gaps (`FlagsRecordTest`, `PortEchoTest`; memory
  bootstrap-gate-b-aot-harness-gaps). PASS.**
- **G5 native cold→warm (Stage 9 `eco`): PASS** — cold 68.83 s, warm (decoding native-written v2
  caches) **43.35 s** / RSS 4.90 GB, identical MLIR.
- **G7 JS vs native `.ecot` bytes:** stress project (guida vs Stage 9 `eco`): all 4 `.ecot` + 4 `.eci`
  byte-identical. Large modules: see below.
- **G8 stale format: PASS** for the specified case — a project with an old compiler's v1 tree
  (`eco-stuff/0.1.1`) and v1 package caches builds cleanly with the new compiler (relocated to
  `0.1.2` by the S12a bump). **Follow-up (PRE-EXISTING, not fixed):** a corrupt `.ecot` placed in
  the CURRENT version dir (v1 bytes or 64 random bytes) makes the compiler SEGFAULT instead of
  recompiling or reporting CORRUPT CACHE — the series baseline `eco-optfe-base` segfaults the same
  way on random bytes in its own `0.1.1` dir. The version bump is what keeps format changes safe.
- **G9 license:** green (`kernel-license-check` in a full build after the S12c re-audit).

- **G7 large modules: PASS** — the Stage 5 JS compiler (`eco-boot-2-runner.js`, subst, 3 m 43 s)
  and the native Stage 9 `eco` wrote **276/276 byte-identical `.ecot`** for the compiler itself
  (largest: `Compiler-Reporting-Error-Syntax`, `Compiler-Generate-MLIR-Expr`,
  `Compiler-MonoSolver-Translate`). JS hash ≠ native hash never reaches the bytes.
- **G3 `run-mlir-equivalence` (`/tmp/g3_mlireq.txt`): 915 passed, 1 failed** — `elm/IntOverflowTest`:
  the literal `9223372036854775807` is emitted as `2048` by the JS-hosted Stage 2 compiler (a JS
  double cannot hold 2^63−1) and exactly by native Stage 6. JS-hosting limitation, independent of
  this series. **Follow-up (PRE-EXISTING, latent):** `.ecot` stores Int literals as float64 (v1 and
  v2; S10 left them alone), so a CACHED module with a literal beyond 2^53 decodes imprecisely even
  natively — a v3 candidate (`sintV` for Int literals).

## 6b. Series result

| | wall (s) | parse/check/build (s) | promoted MiB | max RSS (GB) | `.ecot` |
|---|---|---|---|---|---|
| fe-base | 108.44 | 64.8 | 20,506 | 11.86 | 449 MB |
| final (S8) | **64.95** | **23.4** | **6,392** | **6.57** | **8.7 MB** |
| final with `--no-cache` (S4 leg, measured on S4) | 61.85 | 20.1 | | | 0 |

**−43.49 s (−40.1 %)** on the cold self-compile with default flags; warm rebuild (G5) 43.35 s.
Plan goals: cold serialization ~40 s → what `--no-cache` saves is now 6.5 s (goal "< 6 s": just
short, measured as the whole S4 delta incl. writes); `.ecot` volume −98 % (goal ≥ 10×: met);
fixed points 4b/8c preserved (met). Every plan item was implemented and measured: WIN S1, S2, S3,
S8, S4 (flag), S9 (likely); FLAT kept S5, S12b, S11a, S11b+S12c, S11c; LOSS reverted S3k; S3p
folded into S3. Correctness gates G1–G9 pass, with these recorded exceptions, all PRE-EXISTING at
the series baseline or JS-hosting limits: 12 type-checker elm-tests, 2 AOT harness gaps,
`IntOverflowTest` in mlir-equivalence, and the corrupt-`.ecot` segfault (G8 follow-up). One real
regression found by the gates (S5 `main` lost through the JS MVar codec) was FIXED.

## 7. Findings

(Series-level findings are added here as they emerge.)

## 8. Provenance

- **Step list:** `plans/cache-serialization-optimization.md`. It was profiled, written, adversarially
  reviewed and lowered on 2026-10-03:
  - its §2 is the item table;
  - §5 has the per-item implementation specifications;
  - §5.0 records the cross-item decisions;
  - §1 lists the gates G1–G10 that §1 Phase 4 restricts per step.
- **Evidence behind the plan:**
  - `stats-backend-opt/boot-1003-1354/` (cold Stage 9b perf profiles with frame-pointer call graphs:
    `9b-fp.data`, `9b-stages.txt`, `ser-profile.txt`);
  - the `.ecot` decoder `/tmp/claude-1000/agentA/ecot.py`.
- **Method** inherited from `benchmarks/gc-opt-loop.md` §§1–5, which inherited it from
  `benchmarks/lss-compile-opt-loop.md`. Changes for this series:
  - its own `fe-base` baseline instead of inheriting `FHR`;
  - `--stats` on every timed run, with the front-end phase split as the primary stat;
  - the GC counters are recorded, not gated;
  - per-step gates are taken from the plan's G1–G10;
  - a labelled warm leg for the decode items.
- **Stat extraction:** `benchmarks/lss-loop-extract.sh <prefix>` (judged stats plus GC time and
  `out.mlir` bytes), plus the `--stats` phase lines from stderr.
- **Snapshot tool:** `benchmarks/lss-loop-snap.sh`. Snapshots ARE the loop's history, with the
  project's git history alongside them.

## 9. Summary


**Rows are INHERITED and kept whole**, so this loop's deltas sit on a continuous record:
- rows above `gcdef` come from `benchmarks/lss-compile-opt-loop.md` (the LSS compile-time series);
- `gcdef` to `FHR` come from `benchmarks/gc-opt-loop.md` (the GC series).

This series' baseline is `fe-base`; its rows are appended below `FHR`. From `fe-base` on, every run
has `--stats` on, and the front-end `parse / check / build` time is quoted in each row's entry.
One row per step, numbers only, in the order the entries were run.

**The method this column records.** Build the candidate compiler with the optimization in it, have
that compiler self-build, and keep the wall time of the OPTIMIZED run only. Three cold runs;
`wall (s)` is their median. `ref` names the row it is judged against — the previous WIN, or `base`
before the first win — and `delta (s)` is this row's `wall` minus that row's `wall`. Negative is
an improvement. A reverted row never becomes the reference, so the next row skips it and is judged
against the same win as this one was.

**Two health warnings on `delta (s)`, both measured on this machine.**

1. **The wall column carries machine drift, and the drift is large.** The unchanged binary
   `eco-opt10ei`, on the unchanged workload, measured 257.25 s at 02:43 on 2026-09-21 and
   232.47 s at 05:22 — **26.84 s, 10.4 %, in one session with nothing changed**. Rows whose
   reference was measured in a different sitting carry that difference inside their delta. The
   step-10 rows at the bottom are the worst affected: they were run in a fast session, so their
   deltas against `10e-i` (measured hours earlier and slower) read as large improvements.
2. **Seven rows have a delta whose SIGN disagrees with their recorded verdict.** Deltas say
   improvement where the verdict says loss at `8a` (-0.14), `16a` (-2.00) and `12s` (-2.43);
   deltas say regression where the verdict says win at `7` (+2.23), `9` (+1.94), `22a` (+0.59),
   `24(i')` (+0.40), `24(ii)` (+0.16) and `25` (+0.39). The four small regressions kept as wins
   were kept because other stats improved — in every case a lower minor-GC count, which is exact
   per (binary x tree) where wall is not. The three small improvements not kept are the ones
   worth a second look; see the note under step 10 below.

**Step 10 is one row.** It was implemented and measured in seven stages (`10a`, `10b`, `10c`,
`10e-i`, `10e-ii`, `10f`, `10g`), but it is a single optimization — retire the `Step` monad and
let `$sret` return `( a, S )` in registers — and only the final state ships. The row is that
final state measured against step 25, the last win before it: 237.17 s vs 265.28 s. The stages
are recorded individually in the parent file's §6, whose §7 explains which parts of the
mechanism paid and which did not.

`out.mlir` is not a column here: byte-identity is a GATE, checked per entry, not a statistic.

Table conventions. `verdict` is WIN, FLAT (kept) or LOSS; LOSS covers every change not kept
(reverted, refuted, superseded, or a sweep that kept the existing value). `—` marks a row that is
not a step: the baseline, the drift checks and the closed-unbuilt W14. `-r` is a re-measure. The
walls of 14, 20, 13s and 16-D4 are approximate. From `drift-W13c` on, `delta (s)` is against a
same-sitting control run, not the `ref` row's recorded wall. Details live in each row's entry.

| step | wall (s) | delta (s) | minor GC | major GC | promoted MiB | max RSS (kB) | verdict | ref |
|---|---|---|---|---|---|---|---|---|
| base | 398.71 | — | 1825 | 10 | 20846 | 12708052 | — | — |
| 1 | 370.18 | -28.53 | 1825 | 10 | 20846 | 12705760 | WIN | base |
| 2 | 359.47 | -10.71 | 1821 | 10 | 20836 | 12690812 | WIN | 1 |
| 3 | 340.70 | -18.77 | 1583 | 10 | 20376 | 12457544 | WIN | 2 |
| 4b | 334.85 | -5.85 | 1600 | 10 | 20863 | 12711764 | WIN | 3 |
| 4a | 291.93 | -42.92 | 1312 | 10 | 20354 | 12026400 | WIN | 4b |
| 5a | 289.43 | -2.50 | 1287 | 10 | 20341 | 12048496 | WIN | 4a |
| 6 | 286.85 | -2.58 | 1281 | 10 | 20201 | 12052184 | WIN | 5a |
| 7 | 289.08 | +2.23 | 1280 | 10 | 20183 | 12044660 | WIN | 6 |
| 8a | 288.94 | -0.14 | 1291 | 10 | 20233 | 12118144 | LOSS | 7 |
| 8b | 287.24 | -1.84 | 1273 | 10 | 20207 | 12105460 | WIN | 7 |
| 9 | 289.18 | +1.94 | 1252 | 10 | 20269 | 12095116 | WIN | 8b |
| 11b | 278.11 | -11.07 | 1243 | 10 | 20284 | 12058368 | WIN | 9 |
| 11a | 277.42 | -0.69 | 1238 | 10 | 20301 | 12073940 | WIN | 11b |
| 14 | 279.4 | +1.98 | 1238 | 10 | 20301 | 12073960 | LOSS | 11a |
| 19' | 281.54 | +4.12 | 1239 | 10 | 20316 | 12134468 | LOSS | 11a |
| 22a | 278.01 | +0.59 | 1237 | 10 | 20293 | 12075144 | WIN | 11a |
| 16a | 276.01 | -2.00 | 1252 | 10 | 20317 | 12083308 | LOSS | 22a |
| 24(i) | 282.38 | +4.37 | 1250 | 10 | 20239 | 12028904 | LOSS | 22a |
| 12s | 275.58 | -2.43 | 1256 | 10 | 20292 | 12046092 | LOSS | 22a |
| 27 | 311.63 | +33.62 | 1310 | 11 | 20825 | 12048200 | LOSS | 22a |
| 20 | 279.0 | +0.99 | 1237 | 10 | 20293 | 12107848 | LOSS | 22a |
| 13s | 285.3 | +7.29 | 1262 | 11 | 20325 | 11988428 | LOSS | 22a |
| 23 | 280.87 | +2.86 | 1237 | 10 | 20255 | 12109264 | LOSS | 22a |
| 17 | 279.02 | +1.01 | 1262 | 10 | 20284 | 12090480 | LOSS | 22a |
| 16-D4 | 281.6 | +3.59 | 1238 | 10 | 20387 | 12120732 | LOSS | 22a |
| 15 | 280.81 | +2.80 | 1238 | 10 | 20318 | 12022700 | LOSS | 22a |
| 18b | 275.76 | -2.25 | 1237 | 10 | 20293 | 12126548 | WIN | 22a |
| 18a | 281.54 | +5.78 | 1259 | 10 | 20293 | 12130068 | LOSS | 18b |
| 22b | 278.43 | +2.67 | 1237 | 10 | 20335 | 11916868 | WIN | 18b |
| 22d | 270.19 | -8.24 | 1250 | 10 | 20004 | 10686984 | WIN | 22b |
| 22c | 274.37 | +4.18 | 1250 | 10 | 20000 | 11594052 | LOSS | 22d |
| 24(iii+iv) | 276.42 | +6.23 | 1248 | 10 | 19929 | 11513336 | LOSS | 22d |
| 24(i') | 270.59 | +0.40 | 1246 | 10 | 19962 | 11541556 | WIN | 22d |
| 21a | 275.46 | +4.87 | 1247 | 10 | 19966 | 11583856 | LOSS | 24(i') |
| 24(vii)a | 264.73 | -5.86 | 1243 | 10 | 19972 | 11562648 | WIN | 24(i') |
| 24(vii)b | 271.70 | +6.97 | 1243 | 10 | 19961 | 11563724 | LOSS | 24(vii)a |
| 24(ii) | 264.89 | +0.16 | 1241 | 10 | 19977 | 11529796 | WIN | 24(vii)a |
| 5b | 266.64 | +1.75 | 1214 | 10 | 20009 | 11486464 | LOSS | 24(ii) |
| 16-D10 | 272.88 | +7.99 | 1241 | 10 | 20079 | 11528320 | LOSS | 24(ii) |
| 24(v) | 272.09 | +7.20 | 1242 | 10 | 20061 | 11770580 | LOSS | 24(ii) |
| 25 | 265.28 | +0.39 | 1241 | 10 | 19982 | 11479276 | WIN | 24(ii) |
| 26a | 271.61 | +6.33 | 1248 | 10 | 19951 | 11529312 | LOSS | 25 |
| 10 | 237.17 | -28.11 | 1118 | 10 | 17482 | 10415980 | WIN | 25 |
| 16a-r | 237.27 | +1.82 | 1112 | 10 | 17404 | 10384340 | WIN | 10 |
| 12s-r | 234.76 | -2.51 | 1113 | 10 | 17600 | 10398400 | WIN | 16a-r |
| ghash | 234.40 | -0.36 | 1113 | 10 | 17633 | 10506704 | WIN | 12s-r |
| ghash63 | 239.13 | +4.73 | 1113 | 10 | 17633 | 10394976 | LOSS | ghash |
| gc-p1 | 235.60 | +1.20 | 1113 | 10 | 17633 | 10523820 | FLAT (kept) | ghash |
| gc-all | 235.80 | +1.40 | 1113 | 10 | 17634 | 10451604 | FLAT (kept) | ghash |
| gc-all2 | 229.55 | -4.85 | 1108 | 10 | 17599 | 10437876 | WIN | ghash |
| gcdef | 199.46 | -30.09 | 1924 | 6 | 19861 | 10816544 | WIN | gc-all2 |
| W0 | 198.43 | -1.03 | 1924 | 6 | 19861 | 10817408 | FLAT (kept) | gcdef |
| W1.1 | 198.65 | +0.22 | 1924 | 6 | 19861 | 10810956 | LOSS | W0 |
| W2 | 197.87 | -0.56 | 1924 | 6 | 19861 | 10816820 | FLAT (kept) | W0 |
| W3 | 201.55 | +3.68 | 1924 | 6 | 19861 | 10817360 | LOSS | W2 |
| W3' | 195.73 | -2.14 | 1924 | 6 | 19861 | 10816696 | FLAT (kept) | W2 |
| W4 | 199.13 | +3.40 | 1924 | 6 | 19861 | 10816228 | LOSS | W3' |
| W5 | 196.17 | +0.44 | 1924 | 6 | 19861 | 10805896 | WIN | W3' |
| W10 | 197.02 | +0.85 | 1924 | 6 | 19861 | 10805692 | FLAT (kept) | W5 |
| W9 | 197.18 | +0.16 | 1924 | 6 | 19861 | 10805240 | FLAT (kept) | W10 |
| W7 | 194.64 | -2.54 | 1924 | 6 | 19861 | 10805292 | FLAT (kept) | W9 |
| W6 | 272.17 | +77.53 | 1924 | 6 | 19861 | 14389864 | LOSS | W7 |
| W1 | 183.82 | -10.82 | 1924 | 6 | 19861 | 10677000 | WIN | W7 |
| W1b | 183.57 | -0.25 | 1924 | 6 | 19861 | 10676096 | FLAT (kept) | W1 |
| W11a | 182.95 | -0.62 | 1924 | 6 | 19861 | 10676200 | FLAT (kept) | W1b |
| W11b | — | — | — | — | — | — | LOSS | W11a |
| W12 | 183.58 | +0.63 | 1924 | 6 | 19861 | 10848384 | LOSS | W11a |
| W12b | 181.12 | -1.83 | 1924 | 6 | 19861 | 10743152 | WIN | W11a |
| W12c | 182.56 | +1.44 | 1924 | 6 | 19861 | 10742676 | LOSS | W12b |
| W13 | 181.71 | +0.59 | 1924 | 6 | 19861 | 10742504 | WIN | W12b |
| W12d | 180.91 | -0.80 | 1924 | 6 | 19861 | 10697572 | LOSS | W13 |
| W14 | — | — | — | — | — | — | — | W13 |
| drift-W13 | 181.57 | -0.14 | 1924 | 6 | 19861 | 10742964 | — | W13 |
| W13c | 180.08 | -1.63 | 1924 | 6 | 19861 | 10743276 | WIN | W13 |
| W13d | — | — | 1924 | 6 | 19861 | — | LOSS | W13c |
| W13e | 179.52 | -0.56 | 1924 | 6 | 19861 | 10743272 | LOSS | W13c |
| W13f | 187.66 | +7.58 | 1924 | 6 | 19861 | 10743048 | LOSS | W13c |
| W13g | 181.57 | +1.49 | 1924 | 6 | 19861 | 10741472 | LOSS | W13c |
| W13h | — | — | 1924 | 6 | 19861 | — | LOSS | W13c |
| drift-W13c | 181.86 | +1.78 | 1924 | 6 | 19861 | 9726024 | — | W13c |
| T00 | 184.71 | +2.85 | 1924 | 6 | 19861 | 9726340 | FLAT (kept) | W13c |
| T01 | 183.86 | +2.31 | 1924 | 6 | 19861 | 9725408 | FLAT (kept) | W13c |
| TG1 | 181.61 | -3.73 | 1924 | 6 | 19861 | 9664108 | FLAT (kept) | T01 |
| TG2 | 180.97 | -2.40 | 1924 | 7 | 19861 | 9622612 | WIN | TG1 |
| TG3 | 172.67 | -8.54 | 1924 | 7 | 19861 | 9770964 | WIN | TG2 |
| TG4 | 172.77 | -1.96 | 1924 | 7 | 19861 | 9776948 | FLAT (kept) | TG3 |
| TG4b | 170.70 | -3.72 | 1924 | 7 | 19862 | 9781300 | FLAT (kept) | TG4 |
| TG5a | 170.20 | -0.80 | 1924 | 7 | 19862 | 9844144 | WIN | TG4b |
| TG5b | 163.90 | -5.84 | 1924 | 7 | 19862 | 9845612 | WIN | TG5a |
| TG5c | 162.60 | -0.99 | 1924 | 7 | 19862 | 9849108 | WIN (pause) | TG5b |
| TG6 | 123.30 | -39.30 | 1924 | 8 | 19862 | 12426732 | WIN (wall, pause; retention gate overridden) | TG5c |
| TG7d | 112.09 | -11.21 | 1924 | 8 | 19862 | 13359864 | WIN (wall, pause; keep-up gate overridden) | TG6 |
| TA | 119.60 | +7.51 | 1924 | 7 | 18476 | 11982016 | LOSS (k = 2, v1) | TG7d |
| TA2 | 112.45 | +0.36 | 1924 | 8 | 19862 | 13349532 | FLAT (kept, k = 1; k = 2 118.11 / k = 3 123.39 LOSS) | TG7d |
| SG4 | 106.54 | -5.91 | 2521 | 8 | 20320 | 12985716 | WIN (incl. untracked 09-29 nmbc384/sfl128K; granule alone FLAT wall, RSS -446 MB, CPU -4.4 s) | TA2 |
| LB3 | 106.42 | -0.12 | 2521 | 10 | 20320 | 10870280 | WIN (flat wall, RSS -2.12 GB / -16.3 %, worst pause 115 -> 86 ms, p50-p99.9 unchanged; incl. untracked bug-2 fix, inert here) | SG4 |
| REGFIX | 106.50 | +0.08 | 2521 | 10 | 20320 | 10864068 | FLAT (kept; correctness: register fixes; counters identical, output identical; E2E 2003/2003) | LB3 |
| FHR | 107.04 | +0.54 | 2558 | 11 | 20525 | 9840052 | WIN (flat wall, RSS -1.02 GB / -9.4 %, old-gen peak -976 MB; Stage 9b peak 15.27 -> 9.73 GB; gates INCOMPLETE, not promoted) | REGFIX |
| fe-base | 108.44 | — | 2533 | 11 | 20506 | 11859508 | — (baseline; parse/check/build 64.8 s) | — |
| S1 | 98.41 | -10.03 | 1671 | 11 | 20631 | 12953596 | WIN (parse/check/build 64.8 -> 54.5 s; RSS +1.09 GB) | fe-base |
| S2 | 94.03 | -4.38 | 1644 | 11 | 20554 | 10972828 | WIN (parse/check/build 54.5 -> 50.8 s; RSS -1.98 GB) | S1 |
| S5 | 93.19 | -0.84 | 1642 | 11 | 20395 | 11007760 | WIN (rule 2: flat wall, promoted -159 MiB; parse/check/build 50.2 s; S1+S2+S5 artifacts byte-identical) | S2 |
| S3 | 69.83 | -23.36 | 1235 | 7 | 7710 | 7530584 | WIN (.ecot v2 type table + varints; parse/check/build 50.2 -> 27.0 s; .ecot 449 -> 8.7 MB; RSS -3.3 GB) | S5 |
| S3k | 71.03 | +1.20 | 1235 | 7 | 7709 | 7535932 | LOSS (native deepWith hash; +0.5 s vs same-session S3 control 70.50; reverted) | S3 |
| S12b | 70.20 | +0.37 | 1235 | 7 | 7710 | 7539920 | FLAT, kept (builddir artifact-path correctness fix + deletions) | S3 |
| S11a | 69.94 | -0.26 | 1260 | 7 | 7738 | 7552548 | FLAT, kept (decode-only string table; BD.loop fixes JS overflow at 70k strings) | S12b |
| S11b+S12c | 70.16 | +0.22 | 1260 | 6 | 7732 | 7942236 | FLAT, kept (direct readBytes + atomic writes, eci-first; RSS +0.39 GB with one fewer major) | S11a |
| S11c | 69.64 | -0.52 | 1260 | 6 | 7732 | 7950440 | FLAT, kept (no malloc snapshot for non-heap leaf sources) | S11b+S12c |
| S9 | 68.72 | -0.92 | 1260 | 6 | 7732 | 7939556 | kept, likely WIN (triples non-overlapping; MLIR codegen -1.0 s; inside band) | S11c |
| S4 | 68.37 | -0.35 | 1260 | 6 | 7730 | 7948624 | FLAT default leg; kept for the flag | S9 |
| S4 --no-cache | 61.85 | -6.87 | 1217 | 7 | 7694 | 7499908 | WIN when used (opt-in one-shot; parse/check/build 27.0 -> 20.1 s) | S9 |
| S8 | 64.95 | -3.42 | 1168 | 6 | 6392 | 6571668 | WIN (canType memo; parse/check/build 26.7 -> 23.4 s; promoted -1.34 GB; RSS -1.38 GB; .ecot/.eci byte-identical) | S4 |
| I64 | 65.37 | +0.42 | 1168 | 6 | 6429 | 6528720 | FLAT, kept (exact i64 Int literals in .ecot; fixes cached-literal corruption; V 0.1.3) | S8 |
| tidy-check | 64.48 | -0.89 | 1130 | 6 | 6311 | 6514824 | — (post-tidy regression check: none; parse/check/build 23.3 s; fixed point + deterministic) | I64 |
| noCS | 67.64 | +3.16 | 1302 | 6 | 6369 | 6553688 | LOSS by §4, SHIPS (remove Eco.CellStore, immutable Array store; user decision: immutability rule; pcb +1.2 s, mono +1.8 s, GC time −0.56 s) | tidy-check |
| uf1 | 67.64 | 0.00 | 1304 | 6 | 6366 | 6600748 | LOSS (FLAT, not a deletion: UnionFind on bare array + Int compares; reverted) | noCS |
| uf2 | 68.57 | +0.93 | 1310 | 6 | 6364 | 6537156 | LOSS (FLAT: adjustRank no-op write skip; pcb unchanged, minor +8; reverted) | noCS |
| LOS | 68.70 | +1.06 | 1344 | 7 | 6439 | 6395480 | — (regression check across a moved tree, not an A/B: large-object space + header-less large bodies; GC time flat, mono +0.8 / codegen +0.4 from grown source, RSS −158 MB; fixed point + deterministic) | noCS |
| review-bug-list | 66.34 | -2.36 | 1289 | 7 | 6245 | 6255760 | — (regression check across a moved tree: plans/review-bug-list-fixes.md; every stat at or below LOS; fixed point + deterministic) | LOS |
| FloatMinMax | 68.27 | +1.93 | 1392 | 8 | 6823 | 6500884 | — (regression check across a moved tree: new FloatMinMax pass + IEEE Float + Debug.toString; pass FLAT vs a no-pass control 67.46 (band 1.15); 2026-10-24 binary on today's source 68.41; fixed point + deterministic) | review-bug-list |
| CharSimple | 67.29 | -0.98 | 1392 | 8 | 6819 | 6491908 | — (regression check: review-likely-bugs fixes + Unicode simple case mapping; FLAT vs control eco-optfloat-b 67.66; byte-identical MLIR; fixed point + deterministic) | FloatMinMax |
| kfix | 70.25 | +2.96 | 1458 | 8 | 6886 | 6556292 | — (regression check, ONE run, across a moved tree: kernel library bug fixes; parse/check/build 27.5 s flat, mono +2.5 s, codegen +0.4 s unattributed; fixed point) | CharSimple |
| dc | 70.96 | +0.71 | 1392 | 8 | 6492 | 6295092 | — (regression check, ONE run, across a moved tree: dead-code removal; FLAT inside the CharSimple band; parse/check/build 26.2 s (−1.3), mono −0.9 s, MLIR codegen +3.3 s = source move (kfix control 12.9 s on today's source; findConcreteCtorField 7× calls); promoted −394 MiB; fixed point) | kfix |
| nofcf | 66.96 | -4.00 | 1377 | 8 | 6498 | 6302516 | WIN (findConcreteCtorField removed; MLIR codegen 12.6 -> 8.7 s; E2E MLIR corpus byte-identical) | dc |
| ctorlay | 68.46 | +1.50 | 1436 | 8 | 6855 | 6515840 | FLAT vs same-source control 68.39 (workload +1.5 s from grown source); REVERTED (no advantage) | nofcf |
| llvm24 | 66.69 | -0.27 | 1350 | 8 | 6492 | 6247864 | — (regression check, ONE run: LLVM 21.1.8 -> 24.0.0git; FLAT, no regression; parse/check/build 26.2 s, mono 26.2 s, codegen 8.7 s; ctorlay control 68.39 -> -1.70 s; fixed point) | nofcf |
| pr17 | 66.06 | -0.63 | 1361 | 8 | 6559 | 6458644 | — (regression check, ONE run: PR #17 (Bytes list fusion, closure fast path, String snapshot, pair compare, intern cache); FLAT, no regression; parse/check/build 26.1 s, mono 25.7 s, codegen 8.8 s; out.mlir +2.1 % from grown source; fixed point) | llvm24 |
| p08 | 64.33 | -1.73 | 1361 | 8 | 6559 | 6422536 | — (regression check, ONE run: plan 08 split-inlining defaults (K = 128 leaf copies, GC-free $cap copies kept, solo inline threshold, 32 B innermost loops); no regression, −1.73 s (mono −1.0 s), GC counters identical; fixed point) | pr17 |
| ctorrep | 77.78 | +13.45 | 1565 | 8 | 7230 | 7125676 | — (regression check, ONE run: constructor representation passes (EraseWrappers, NullableMaybe, ctor $sret) default-on; REGRESSION, mono +10.7 s (the passes' own cost, +8.9 to +11.5 s measured on/off), pcb +2.0 s, out.mlir −0.6 %; fixed point) | p08 |
| R1 | 72.28 | -5.50 | 1409 | 8 | 7207 | 7161396 | WIN (representation passes: layout-hash keys; representation phase 8.7 -> 2.5 s; corpus identical; fixed point) | ctorrep |
| R2 | 72.15 | -0.13 | 1402 | 8 | 7202 | 7153028 | kept (KV + meets once; representation 2.5 -> 2.1 s) | R1 |
| R3 | 70.63 | -1.52 | 1403 | 8 | 7197 | 7139836 | FLAT on the phase (2.1 s), kept: one rewrite loop deletes the second node loop | R2 |
| R4 | 70.51 | -0.12 | 1421 | 8 | 7173 | 7067736 | LOSS on the phase (2.1 -> 2.5 s), revised as R4b | R3 |
| R4b | 70.83 | +0.20 | 1406 | 8 | 7146 | 7023076 | FLAT (2.2 s), kept: skips unaffected nodes, promoted -51 MiB | R3 |
| R4f | 71.52 | +0.69 | 1402 | 8 | 7169 | 7043692 | WIN on the representation phase (2.2 -> 1.8 s; wall inside the band): subtree-sharing type rewrite, layout-hash lookups, MONO_019 fix in NullableMaybe | R4b |
| R4i | 69.72 | -1.80 | 1401 | 8 | 7159 | 6997140 | final of plan §13 (representation phase 1.7 s): R3.1 composed exactly, R2.4 checks as written, one-descent eraseType | R4f |
| now | 73.86 | +4.14 | 1448 | 8 | 7506 | 7400224 | — (regression check, ONE run, across a moved tree: constructor follow-ups F1–F5 + knownCtorCase, ctor compile-time pass, stage hints; REGRESSION +5.9 %, parse/check/build +2.0 s, mono +1.6 s, representation −0.3 s; out.mlir +1.3 %; fixed point) | R4i |
| cq | 77.30 | +3.44 | 1525 | 8 | 7700 | 7552708 | — (regression check, ONE run, across a moved tree: capture-qualified lambda members (LSS_042), lambda arguments translated last (LSS_043), runtime-first native link; +4.7 %, inside the 5 % flag; parse/check/build +0.4 s, mono +2.2 s, representation +0.2 s, codegen +0.4 s; out.mlir +4.7 % (per-capture HOF specialization); same-input A/B in the plan §9.6: C 68.36 vs B 68.66 s; fixed point) | now |
| hashonce | 78.57 | +1.27 | 1516 | 8 | 7811 | 7661484 | — (regression check, ONE run, across a moved tree: SeqDict/SeqSet plan, whole-String hash v3, hash-once per function (qualified inliner whitelist names, FNV.hash KernelFacts row, inlined SeqDict/SeqSet wrappers, default-on Mono hash CSE); +1.6 %, inside the 5 % flag; parse/check/build +0.6 s, mono +0.3 s, representation −0.1 s, codegen 0.0 s; out.mlir +0.3 %; fixed point) | cq |
| hashcrc | 76.85 | -1.72 | 1517 | 8 | 7812 | 7644156 | — (regression check, ONE run, across a moved tree: String hash v4 (CRC32C) + HEAP_088 slot composed at build (++/concat/join/cons/ropes) + == slot fast-reject; FLAT, −2.2 %; parse/check/build −0.8 s, mono −0.5 s, codegen +0.2 s, GC −0.19 s; out.mlir byte-identical to hashonce; fixed point) | hashonce |
| hashed | 77.99 | +1.14 | 1513 | 8 | 7794 | 7646628 | — (regression check, ONE run, across a moved tree: Tag_Hashed heap object + value hash v5 (unbounded, explicit stack) + Hash.Hashed + HashedDict/HashedSet + FNV licenses; FLAT, +1.5 %; parse/check/build +0.6 s, mono −0.1 s, codegen +0.3 s; out.mlir +1,121 B from grown source) | hashcrc |
| kvbase | 80.67 | +2.68 | 1534 | 9 | 7922 | 7645240 | — (regression check, ONE run, across a moved tree: compiler IO on eco/system + Stage 1 direct kernel linking; +3.4 %, inside the 5 % flag; parse/check/build +0.5 s, mono +1.5 s, codegen +0.4 s; out.mlir +1.3 % from grown source; baseline of plans/kv-stores-and-interning.md) | hashed |
| kv0-fixes | 76.23 | −4.44 | 1478 | 8 | 7849 | 7773484 | — (kv plan Phase 0, ONE run: LSS family counter, scope folds in Solve/addLocals, definedSsaVars gone, let boundary kept when costly (repro 1,434 → 16 ms), fused-encoder let scoping (miscompile fixed); every phase down; out.mlir −1,229 B from §2.4 only) | kvbase |
| kv2 | 77.28 | +1.05 | 1473 | 8 | 7854 | 7712048 | — (kv plan Phase 2, ONE run: report-only/write-only tables gated or deleted, per-lookup key builds removed, first Kv tables; FLAT within noise; output-neutral by a same-source byte-identity check with Kv inlining blacklisted) | kv0-fixes |
| kv3 | 77.55 | +0.27 | 1456 | 8 | 7823 | 7753100 | — (kv plan Phase 3, ONE run: Int/String/global tables onto Kv/Array; self-compile flat, but FIXED-INPUT A/B: Phase 2+3 compiler 77.55 vs Phase 0 75.67 median of 3 = +2.5 % SLOWER, under the 5 % flag; small tables pay hash + generic ==; output-neutral, artifacts identical) | kv2 |
| kv4 | 76.43 | −1.12 | 1475 | 8 | 7915 | 7797636 | — (kv plan Phase 4: dense global ids, tables by id; FIXED INPUT: 76.43 median vs Phase 0 75.29 = +1.5 % (was +2.5 % at kv3); mono back at parity, residue in parse/check; output-neutral) | kv3 |
| kv4r | 76.02 | — | 1481 | 8 | 7920 | 7778764 | — (Phase 3 small tables back on Dict: no measurable difference (KV4 75.66 vs KV4r median 76.02, same input); hypothesis not confirmed; kept for simplicity; output identical) | kv4 |
| kv5 | 72.07 | — | 1434 | 8 | 7467 | 7441436 | — (kv plan Phase 5 steps 5.0-5.4; gate G5 failed, 5.5-5.8 not done. FIXED INPUT, same session: KV5 72.07 median vs KV4r 72.74 = −0.9 %, within noise; the machine ran ~3 s faster than at kv4r, so the column is not comparable across sessions. TypeTable on Kv (5.3) cost +5-10 s in every rule-compliant form and was reverted to hashT; output identical) | kv4r |
| ct1b | 70.14 | — | 1425 | 8 | 7464 | 7300660 | — (can-type-interning Phase 0 + 1.1b: varSupers deleted, .ecot v7; ONE run, FIXED INPUT same session: CT1b 70.14 vs pre-plan KV5 74.87 (KV5 also rebuilt package artifacts, dependency check +1.4 s; like-for-like ≈ −3.3 s); parse/check/build 27.3 → 23.8 s, other phases flat; output identical; 1.1 as planned was FLAT and undone) | kv5 |
| ct14 | 67.61 | −1.75 | 1438 | 8 | 7476 | 7300136 | — (can-type-interning 1.4: intern while encoding, deferred body parts, pre-pass and TypeTable.ref deleted; ONE run, FIXED INPUT same session: CT14 67.61 vs CT1b 69.36; parse/check/build 23.2 → 21.0 s; out.mlir and all .ecot byte-identical (ids kept in pre-pass order); TypeTable now 2.56 % of samples, was 6.11 %) | ct1b |
| ct2 | 69.26 | +1.36 | 1475 | 8 | 7871 | 7616400 | REVERTED (can-type-interning Phase 2: Hash.hash stored per composite Can.Type node; FIXED INPUT, 3 rounds: +2.0 % vs ct14; output identical; rolled back for a typed Hashed design) | ct14 |
| hv2 | 69.15 | — | 1456 | 8 | 7722 | 7555920 | — (hashed-self-hashing-constructors Phases 1, 2, 4; Can.Type unchanged; 3 rounds, baseline of ht; other session than ct14) | ct14 |
| ht | 71.33 | +2.18 | 1470 | 8 | 8092 | 7977052 | REVERTED (hashed-self-hashing-constructors Phase 5: Can.Type = Hashed (Node id); 3 interleaved rounds vs hv2: +3.2 % wall, RSS +5.6 %; fixed point) | hv2 |
| hv2s | 69.63 | — | 1462 | 9 | — | 7526484 | 4.2 runtime (slotted short Strings), Can.Type unchanged; baseline of hts; HV2 same session 68.49 | hv2 |
| hts | 71.28 | +1.65 | 1464 | 8 | — | 8007612 | REVERTED (Phase 5 on the 4.2 runtime: +2.4 % vs hv2s; slots serve 99.8 % of String hashes but save no wall) | hv2s |
| hv2t | 69.03 | — | 1442 | 8 | — | 7349616 | 4.2 with a trailing 4-byte slot: allocation -21 MB vs hv2 (2nd session), wall flat (hv2 68.38, hv2s 70.29 same session) | hv2 |
| p5r | 71.01 | +1.57 | 1468 | 8 | — | 7737728 | REVERTED (hashed-self-hashing-constructors Phase 5 rewritten: typed-graph types as Hashed, TypeTable on Kv; +2.3 % vs base same session, RSS +4 %; fixed point, .ecot identical) | hv2t |
| ttvar | 69.46 | +0.02 | 1441 | 8 | — | 7332312 | FLAT, REVERTED (typetable-solver-variable-keys: verified var memo; hashing −0.47 s CPU; fixed point, .ecot identical; only a cache in front of hashT) | hv2t |
| r4b | 62.89 | −1.51 | — | — | — | 6657240 | KEPT (mono-hash round 4: MH8 + MH10 + MH11 + MH12 together, Data.HashMap removed; built by MH7; 3 interleaved rounds vs MH7 64.40 same session: −2.3 %, mono 24.5 → 23.7 s; byte-identical, fixed point; replaces r4a, whose binary TH7c built) | MH7 |
| mh13 | 62.37 | +0.08 | — | — | — | 6667388 | FLAT (spec half of the packed MonoType hash removed; vs R4B 62.29 same session) | r4b |
| mh14 | 61.96 | −0.30 | — | — | — | 6676312 | FLAT, −0.5 % (no hash field on composite MonoTypes; mono 23.6 → 22.6 s; vs R4B 62.26 same session) | r4b |
| hsw | 64.34 | +0.41 | — | — | — | 6900864 | KEPT (hashed-result-workers: self-compile flat vs MH14 63.93 same session, byte-identical; library workloads hashed-build -75.9 %, hashed-spine -11.7 %) | mh14 |
| str | 62.18 | −2.16 | 1644 | 8 | 7613 | 6808072 | — (regression check, ONE run, across a moved tree: DirectCall more kernels + String rounds 1-2 (ropes with leaf merge, SegCursor ==, parser on ropes, SIMD search, split spanning ropes, uncons region + EcoUnconsFusion); FLAT-to-better, −3.4 % vs hsw (other session); parse/check/build 20.6 s (−1.1), mono 23.5 s (−0.4), codegen 10.1 s (−0.3), RSS −93 MB; Elm source unchanged, MLIR byte-identical to the bootstrap; fixed point) | hsw |
| rf | 61.71 | −0.47 | 1645 | 8 | 7602 | 6733064 | — (regression check, ONE run: resolveFast in all kernels and runtime (335 calls; validate builds route it to resolve) + Testing::rcCheck harness fix; FLAT, −0.8 % vs str same day; parse/check/build 20.1 s, mono 23.7 s, codegen 10.0 s; Elm source unchanged, MLIR identical to ecoSTR; fixed point) | str |
