# Static speculation-prediction loop: experiment protocol (2026-12-17)

This loop tries static prediction methods for `eco-run`'s speculative lowering, one at a time,
most likely first. Each iteration implements ONE method, measures it, saves it as a patch in its
own folder, and restores the tree to the reference. At the end the master (with the user) compares
the rows and picks a winner. The agent running an iteration does not pick a winner.

The methods come from `plans/eco-run-static-speculation-prediction.md` (the study: what the waste
is, the candidates, their predicted scores). With the default policy `refs`, `kSpeculationReach =
3` and the quiet stop (100 ms / 10 %), the optimized compiler self-build speculates about 36,900
units and never calls 27,600 of them: 116 of 215 speculative CPU-seconds are wasted. The aim is
less wasted speculative CPU for no loss of wall time.

Everything an iteration needs is in this file and the `benchmarks/spec-predict-*` scripts. Read
`/work/CLAUDE.md` first (invariants, build rules). Environment rules that apply to every step:
`git` does not work in /work; `grep` is ugrep (alternation `grep -E 'a|b'`); `ulimit -c 0`; never
two heavy jobs at once (a build, a test binary, a measurement); `rm -rf` only on absolute paths;
never wait blindly (the scripts print progress); never edit a script while it runs; never write
under `/work/local-dev/`; no `full`, `check`, E2E gates or bootstraps (only the smoke legs of
step 6).

## 1. Files

| what | where |
|---|---|
| this protocol | `benchmarks/spec-predict-loop.md` |
| scripts | `benchmarks/spec-predict-{dev,eval}.sh` (the two stages), `spec-predict-summary.py` (tables and verdict checks), and the legs they call: `spec-predict-peak.sh` (D1), `spec-predict-wrap.sh` (D1's `$ECO`), `spec-predict-probe.sh` (D2), `spec-predict-startup.py` (D3, E3), `spec-predict-selfbuild.sh` (E1, E2), `spec-predict-ulog.py` (unit-log accounting), `spec-predict-common.sh` (shared settings, start gate, input checks) |
| snapshots | `benchmarks/spec-predict-snap.sh` (a sibling of `lss-loop-snap.sh`: same code, own folder `/work/snapshots/spec-predict-loop/<name>/`, and the trees a speculation change touches: `runtime/src`, `test/jit`, `test/jit-scheduler-tsan`, `test/jit-codemap-tsan`, `test/eco-run`, `test/codegen`, `design_docs/theory`, plus `CMakeLists.txt`, `test/CMakeLists.txt`, `test/main.cpp`, `design_docs/invariants.csv`, `THEORY.md`). The reference snapshot is `ref`. |
| per-method folder (durable, in the repo) | `benchmarks/spec-predict-loop/<NN>-<name>/`: `step.patch`, `NOTES.md`, `results.md`, `summary.md` / `summary-dev.md` / `summary-eval.md` (written by the summary script), `raw/` (small raw files the summary script copies) |
| bulky raw output | `/tmp/ecorun/predloop/<NN>-<name>/` (lost on container restart; the summary keeps what matters) |
| per-method eco-run binaries (durable) | `/home/dev/ecorun-keep/predloop-bin/<NN>-<name>/eco-run` |
| fixed inputs (durable) | `/home/dev/ecorun-keep/predloop-inputs/` (section 2) |

## 2. Fixed inputs

Never regenerated during the loop. `check_inputs` (called by both stages) verifies every file in
`SHA256SUMS` and fails if one changed. All in `/home/dev/ecorun-keep/predloop-inputs/` (not in the
repo: about 240 MB, most of it the reference binary).

| file | sha256 (prefix) | what |
|---|---|---|
| `compiler.mlir` | `6df292a9630215d1` | the compiler's optimized MLIR (`eco-compiler-boot.mlir` of the bound round; also the expected output of every self-build: the fixed point) |
| `bench-opt.mlir` | `88aecd0ab76abc62` | Bench (`examples/benchmarks`), optimized mode, made once by the Stage 1 front end (the bound round's `final/mlir/bench-opt.mlir`) |
| `bench-dev.mlir`, `hello-opt.mlir`, `hello-dev.mlir` | see `SHA256SUMS` | the D3 probes' other programs (the bound round's `final/mlir/`) |
| `bench-aot`, `bench-aot-o0` | see `SHA256SUMS` | Bench lowered AOT from `bench-opt.mlir` (`eco-boot-native bench-opt.mlir -o bench-aot`; `-O=0` for the other), for the optional AOT drift check only (the verdict divides by the baseline's AOT row, section 4) |
| `eco-run-ref` | `a3a4092ea3988d8e` | the reference `eco-run`: the bound round's `eco-run-new`, byte-identical to `build/runtime/src/codegen/eco-run` rebuilt from clean on 2026-12-17 (the build is reproducible) |
| `benchmarks/` | in `SHA256SUMS` | `run.mjs`, `elm.json`, `src/` of `examples/benchmarks` (D1's driver; E3's Bench project) |
| `system-example/` | in `SHA256SUMS` | `elm.json`, `src/` of `examples/system` (E3's Hello project) |
| `jit-core.txt`, `expr-parser.size` | | D1's 26 workloads with categories; expr-parser's native size (D2) |
| `eco-home.tar` | | the package cache (`/tmp/eco-home-work`); restored by the scripts when `/tmp/eco-home-work` is missing |
| `SOURCES.sha256` | | fingerprint of the sources the compiler jobs read from the live tree (`compiler/src`, `eco-kernel`, `system-kernel`, `experimental-kernel`, `build/compiler/version`, `build/compiler/build-kernel/elm.json`, `examples/system`); both stages fail if they changed |
| `expected-digests.txt` | | expected output digests of the D3/E3 rows (recorded at loop setup) |
| `noise.txt` | | the E1 noise figure of section 5 |
| `baseline/` | | the baseline's raw files in the loop's layout (section 4) |
| `bound-round/` | | the bound round's scripts and raw files, verbatim (provenance) |

The self-build (E1, E2) runs in `build/compiler/build-kernel` with `--local-package` paths into
`/work`, exactly as the bound round ran it; so it also needs the bootstrap outputs in that folder
(`elm.json` and the `src`, `src-kernel`, `version` links). The bootstrap was redone at loop setup
(2026-12-17). If `build/compiler/build-kernel/elm.json` is ever missing, `check_inputs` fails:
rebuild with `cmake --build build --target bootstrap` (about 20 min) and confirm that
`build/compiler/build-kernel/bin/eco-compiler-boot.mlir` still has sha256 prefix `6df292a9630215d1`.

## 3. Development and evaluation sets

**A rule tuned on the same run that scores it overstates itself.** The study designed its rules
after looking at the self-build, so the self-build is in-sample for the study's own scores. This
loop therefore splits the programs:

- **Development set (Bench and Hello).** A method's rule and constants may be tuned against these,
  as often as needed (each tuning run is a full `spec-predict-dev.sh`, or one leg of it).
- **Evaluation set (the compiler under eco-run).** Run only after the method is FROZEN. Never used
  to choose or tune a rule or constant. If an evaluation result tempts a change, the change is a
  NEW method (new id), measured again from the start.

How much each program exercises speculation (units in the plan, units first-called, run length;
figures from the unit logs in `00-baseline/results.md`):

| set | program / job | units in plan | first-called | run (s) |
|---|---|---|---|---|
| D2 | Bench json-long (`--warmup 262 --runs 10`) | 6,652 | 84 | 17.8 |
| D2 | Bench, each of 10 workloads (`--warmup 1 --runs 5`) | 6,652 | 74-139 (expr-parser 139, word-freq 107, string-search 87, json 84) | 2.2-3.1 |
| D3 | Hello | 65 | 23 | 0.17 |
| D3 | Bench `--list`; `expr-parser` once | 6,652 | 34; 139 | 1.7; 2.4 |
| E1/E2 | compiler self-build | 74,265 | 14,420 | 143-148 |
| E3 | compiler `make --optimize` of Bench | 74,265 | 13,867 | 89 |
| E3 | compiler `make --optimize` of Hello | 74,265 | 9,036 | 67 |

Hello-sized guests only measure start-up (D3). No third substantial program (not the compiler, not
Bench) that runs headless and deterministically exists in the repo (section 9).

### The measures

| id | measure | command (one leg) | runs | baseline source | enters the verdict |
|---|---|---|---|---|---|
| D1 | jit-core short runs vs AOT: 26 workloads, 3 sequential processes each, `--warmup 1 --runs 5`, median of the process medians, geomean of eco-run / AOT | `spec-predict-peak.sh <id> eco-run o2 <erun>` | 1 row | bound round `peak-new-refs.json` / `peak-aot.json`: **1.071** | yes: overall <= 1.10 |
| D1 p4, o0 | the same pinned to 4 CPUs; at `-O0` against AOT `-O=0` | `DEV_EXTRA=1` | 1 row each | bound round: 1.024; 1.045 | no (information) |
| D2 | speculation accounting with unit logs: json-long (`json=25000 --warmup 262 --runs 10`, the bound round's probe) and 10 workloads (`--warmup 1 --runs 5` at D1 size) | `spec-predict-probe.sh <id> <erun>` | 1 each | json-long: bound round `probe/new-refs-long.*`; the 10: measured at loop setup | no: it shows whether a method does what it claims |
| D3 | start-up: hello/run, bench/list, bench/ep1, dev and opt; to `main`, first output, exit, median of 5 | `spec-predict-startup.py <id> <erun> ...` | 5 (1 if >= 10 s) | bound round `startup-new.csv` | yes: no regression, outputs identical |
| E1 | compiler self-build, -O2: wall, peak RSS, speculative units lowered / used / unused and their CPU-s, lazy pauses, exit wait; output sha == `compiler.mlir` | `spec-predict-selfbuild.sh <id> o2-N <erun>` | 2 | bound round `self.log` rows `self-new-refs-1/2`: **143.02 / 143.29 s** | yes: wall (the limit of section 5), outputs; its wasted CPU-s ranks passing methods |
| E2 | the same at -O0 | `... o0-1 <erun> -O0` | 1 | bound round `self-new-refs-o0`: 147.72 s | no (information); output must match |
| E3 | the compiler under eco-run: `make --optimize` of the Bench project and of the Hello project, unit log | `spec-predict-startup.py <id> <erun> compiler/make-bench:opt:lazy compiler/make-hello:opt:lazy` | 1 each (>= 10 s) | measured at loop setup | no (information; a second held-out job); outputs must match |

Every row records `llvm_assertions=OFF`, the 1-minute load at start, the eco-run binary's sha256
and the flags. **Start gate:** each row waits for a 1-minute load below 1.5 (that is sufficient;
add no other waits); the scripts print the load every minute while they wait and fail after 30
minutes. **Outputs** are checked by every row; a mismatch, a non-zero exit, a missing output or a
row over its time limit stops the stage with `spec-predict: FAIL: ...`.

What could not be kept identical to the bound round's harness (`bound-round/bin/`): the fixed
inputs are read from `predloop-inputs/` instead of `/tmp/ecorun/final/mlir/` and
`build/compiler/build-kernel/bin/eco-compiler-boot.mlir` (same bytes, checked); D1's AOT
re-time row copies a fixed AOT binary instead of lowering at row time; each row has a time limit
and an output check; the self-build script polls every 5 s to print progress (its end time is taken
when the job exits, not by the poll). E3's make-hello is run as class work-large (one run, unit log)
instead of startup.py's work-small (same command).

## 4. The baseline (reference) and the reference snapshot

The reference is the tree of 2026-12-17 (default policy `refs`, `kSpeculationReach = 3`, quiet stop
100 ms / 10 %), snapshot `ref`, binary `predloop-inputs/eco-run-ref` (sha256 `a3a4092ea3988d8e`).
**Every method is a change relative to `ref` and is measured against the baseline row, never
against another method**, except methods 6 and 7, which start from "the best passing method so
far" (section 8).

The baseline is NOT re-measured. Its figures are the bound round's measurements of exactly this
binary (`plans/eco-run-jit-06-speculative-lowering.md`, "Bounded speculation (2026-12-17)"), plus
the figures that round did not take, measured once at loop setup with these scripts
(`spec-predict-loop/00-baseline/results.md` says which is which, with sources). The summary script
reads the baseline from `predloop-inputs/baseline/`, laid out like a method's raw folder.

## 5. The verdict rule (the master's proposal; the user may change it)

A method **PASSES** when all of these hold:

1. **E1 wall** (mean of its 2 runs) <= baseline mean + max(1 %, 2 x observed noise). The observed
   noise is the largest relative spread of the bound round's repeated self-builds of one binary:
   143.02 / 143.29 s (new refs: 0.19 %), 139.28 / 139.25 s (old refs: 0.02 %), 207.38 / 207.40 s
   (off: 0.01 %). 2 x 0.19 % = 0.38 % < 1 %, so the limit is **143.155 x 1.01 = 144.59 s**.
   (`noise.txt` holds 0.00189.)
2. **D1** overall <= 1.10, every workload's self-check ok.
3. **D3 does not regress**: on each of the 6 probes, median exit <= max(the baseline's slowest of
   its 5 runs, 1.05 x baseline median) and median first output <= 1.10 x baseline median.
4. **Outputs identical** in every run: E1 and E2 outputs == `compiler.mlir`; D1 self-checks ok and
   sizes as the baseline; D2 self-checks ok; D3 and E3 digests == `expected-digests.txt`.

Among passing methods the winner is the one with the **lowest wasted speculative CPU on E1**
(`eco-run: speculative units unused` seconds, mean of the 2 runs); ties (within 5 %) broken by E1
wall time, then by the simplicity of the change. A method that fails is still recorded in full.
D1 p4/o0, D2, E2's wall and E3 are information: they explain a result and may veto nothing, but an
entry must comment on a large change in them (for instance E3 wall +10 %).

`spec-predict-summary.py <id> all` prints these checks as PASS / FAIL lines.

## 6. One iteration (exact commands, from `/work`)

Set the variables once: `ID=<NN>-<name>` (e.g. `01-wrappers`), `B=/work/benchmarks`,
`K=/home/dev/ecorun-keep/predloop-inputs`, `ERUN=/work/build/runtime/src/codegen/eco-run`.

1. **The tree is the reference.**
   `$B/spec-predict-snap.sh verify ref` must print `live tree == snapshot ref`, and
   `sha256sum $ERUN | cut -c1-16` must print `a3a4092ea3988d8e`. If not, run step 10 first.
2. **Implement the method** (section 8), in `runtime/src` (and its tests). No change to the unit
   plan (`buildUnitPlan`: CGEN_106, its output feeds the cache keys), to the compiler, the kernels
   or anything that changes the program's output. Read `design_docs/invariants.csv` (CGEN_106 and
   the rows naming speculation, `HEAP_103`) first. Add unit tests for the new rule in
   `test/jit/` (UnitSchedulerTest, JitSpeculationTest or a new file listed in the snapshot trees).
   Tune it on the development set only: `$B/spec-predict-dev.sh $ID-tune<k> $ERUN` (ids like
   `01-wrappers-tune1` keep tuning rows apart; tuning rows are not results).
   **Methods 6 and 7** start from the best passing method so far: after step 1, run
   `$B/spec-predict-snap.sh restore <best-id> && $B/spec-predict-snap.sh verify <best-id>` (its
   frozen snapshot), then implement on top; their `step.patch` (step 4) is still `diff ref $ID`,
   the whole change, and NOTES.md names the base method.
3. **Build only what is needed:** `cmake --build build --target eco-run test` (the test binary
   links the runtime, so it must be rebuilt for the smoke legs to test the change), plus
   `cmake --build build --target jit-scheduler-tsan` if the scheduler's locking changed (then run
   `build/test/jit-scheduler-tsan/jit-scheduler-tsan` once with the smoke legs).
   If a source file was added: `cmake --preset build` first.
4. **Freeze.** From here on the rule and its constants do not change. Snapshot and save:
   ```
   $B/spec-predict-snap.sh snap $ID "<one line: the rule>"
   mkdir -p $B/spec-predict-loop/$ID
   $B/spec-predict-snap.sh diff ref $ID > $B/spec-predict-loop/$ID/step.patch
   mkdir -p /home/dev/ecorun-keep/predloop-bin/$ID && cp $ERUN /home/dev/ecorun-keep/predloop-bin/$ID/eco-run
   ERUN_M=/home/dev/ecorun-keep/predloop-bin/$ID/eco-run
   ```
   Write `$B/spec-predict-loop/$ID/NOTES.md`: the rule in two or three sentences; where each fact
   it uses is computed (file, function, which IR: the unit plan / split facts on the LLVM-dialect
   module, or an analysis of the eco dialect before `runEcoToLLVMPipeline`); each constant and how
   it was chosen (development set only, with the tuning rows' ids); what the method does NOT do.
5. **Smoke legs**, each once, output to a file, read with grep/tail (do not re-run):
   ```
   ulimit -c 0; export ECO_HOME=/tmp/eco-home-work; S=/tmp/ecorun/predloop/$ID/smoke; mkdir -p $S
   build/test/test --filter Unit > $S/unit.txt 2>&1; echo rc=$?        # reference: 51 passed
   build/test/test --filter Jit  > $S/jit.txt 2>&1; echo rc=$?         # reference: 83 passed
   cmake --build build --target run-eco-run-tests > $S/eco-run-tests.txt 2>&1; echo rc=$?   # reference: 129 passed
   ```
   (The reference counts were measured on the reference at loop setup, 2026-12-17: 51/51, 83/83,
   129 cases 0 failed; a method that adds tests raises them, none may fail.) Plus the method's own
   new tests. A failure stops the iteration: fix, go
   back to step 4 with a NEW snapshot name (`$ID-b`), or record the method as failed.
6. **Development stage:** `$B/spec-predict-dev.sh $ID $ERUN_M 2>&1 | tee /tmp/ecorun/predloop/$ID-dev.txt`
   (about 10 min: D1 3.5 min, D2 2 min, D3 1 min, plus the gate waits while the load falls after
   D1). Optional information: `DEV_EXTRA=1` (+8 min), `AOT_RETIME=1` (+1.5 min).
7. **Evaluation stage** (the method is frozen):
   `$B/spec-predict-eval.sh $ID $ERUN_M 2>&1 | tee /tmp/ecorun/predloop/$ID-eval.txt`
   (about 17 min: 3 self-builds of about 2.5 min with gate waits of 1-2 min between them, then E3 about 3 min: make-bench 89 s, make-hello 67 s).
8. **Summary and entry:** `python3 -I $B/spec-predict-summary.py $ID all` writes
   `$B/spec-predict-loop/$ID/summary.md` and copies the small raw files. Write
   `$B/spec-predict-loop/$ID/results.md` from the template of section 7, and append the method's
   row to the summary table of section 10 of THIS file.
9. **If a stage failed** (an output differs, a crash, a time limit): record the failure in
   `results.md` with the error lines and the raw path; the method FAILS; do not "fix and re-run"
   under the same id.
10. **Restore the reference and verify it:**
    ```
    $B/spec-predict-snap.sh restore ref && $B/spec-predict-snap.sh verify ref
    cmake --preset build          # only if the method added or removed a source file
    cmake --build build --target eco-run test # (and `jit-scheduler-tsan` if step 3 built it)
    sha256sum $ERUN | cut -c1-16  # must print a3a4092ea3988d8e (the build is reproducible: rebuilt
                                  # from clean on 2026-12-17 it gave the bound round's binary)
    ```
    If the sha differs although `verify ref` passes, say so in the entry (and investigate before
    the next method: a stale object or a changed build setting). The comparison itself does not
    depend on the rebuilt binary: methods are measured with their kept copies
    (`predloop-bin/<id>/eco-run`) against the recorded baseline of `eco-run-ref`.

Correctness gates beyond the smoke legs (the full gate, the E2E suites, a bootstrap, the TSan
harness if not built in step 3) are NOT run per method: they are batched for the winner only, on
the user's go.

## 7. Results entry template (`spec-predict-loop/<NN>-<name>/results.md`)

```
# <NN>-<name>: <one-line rule>

Date; eco-run sha256 (16); method folder files; raw folder; dev and eval start times and loads.
Rule summary (link NOTES.md). Development-set tuning: ids of the tuning rows, what changed between them.

## Verdict: PASS | FAIL (<which check>)
(the PASS/FAIL lines of summary.md, verbatim)

## Tables
(paste summary.md's D1, D2, D3, E1/E2, E3 tables: each row next to the baseline)

## Reading
At most 15 lines: did the method do what it claims (D2: fewer speculated / unused units, less
wasted CPU, same used units)? Where did wall time move (E1 lazy pauses vs speculative CPU)? Any
information row that moved a lot (E3, D1 p4/o0) and why. Anything unverified.
```

## 8. The methods, in this order

Each is relative to `ref` unless stated. An agent may refine its method's rule on the development
set but must not change which idea it tests. For each: where the facts it needs can be computed.

**Where facts live.** The speculation graph is `buildUnitRefs` (`runtime/src/codegen/EcoUnitPlan.cpp`)
-> `referencedUnits` (`runtime/src/codegen/EcoSplit.cpp`), over the split facts' symbol graph
(`symgraph::Graph`, `runtime/src/codegen/Passes/EcoSymbolGraph.h`) of the LLVM-dialect module after
`runEcoToLLVMPipeline` (`EcoProgramLoader.cpp` step 2). The graph ALREADY labels each edge
(`Graph::outKind`): `Call` (a direct `llvm.call`, or an `addressof` used only as an indirect call's
callee with the right type), `CallMismatch`, `Address` (anything else: a closure's evaluator
descriptor `__eco_evaldesc_*`, a global's initialiser, a stored function pointer). Wrappers are named
by `EcoToLLVMClosures` (`__closure_sat_<target>_n<N>[k]`, `__closure_wrapper_typed_<target><kind>`)
and reached through the `__eco_evaldesc_<wrapper>` globals that closure creations name. So edge
kind, wrapper identity, unit sizes (`Unit::ops`) and distances are cheap per-reference facts available
today in `referencedUnits` without new infrastructure: a method can build its own graph there (or
next to it) from `g.outKind` and the node names. `buildUnitRefs` is also the unit log's `refs` column
(Design 18 of `plans/eco-run-jit-05-lazy-engine.md`); a method should give the scheduler its own
graph (`SpeculationOptions::buildRefs`, `EcoLazyEngine.cpp`) and leave the unit log's `refs`
unchanged, so the analysis scripts keep reading the full graph. The order of the speculative queue
is `UnitScheduler`'s heap of `Offer {anchor, depth, unit}` (`EcoUnitScheduler.cpp`,
`noteReferencesLocked` / `takeSpeculative`). Facts about the Elm program's structure (whether a
closure is applied, `case` arms ending in a crash or building an `Err`) exist only on the eco
dialect, before `runEcoToLLVMPipeline` lowers it in place: a method that needs them must compute
them in `EcoProgramLoader` before step 2 and carry them across by symbol name (the eco function
names survive lowering for ordinary functions and lambdas) in a side table, never as new IR
attributes (attributes would change the lowered module the plan and the cache keys are made
from). Facts that need Elm types (Maybe / Result, error types) are not in the MLIR at all and are
out of scope (they would need GlobalOpt to emit them, which changes the fixed inputs).

1. **`01-wrappers`**: closure wrapper units are transparent in the speculation reference graph:
   never speculated on their own; a reference to a wrapper counts as a reference to its target.
   No change to the unit plan. Facts: wrapper names and the evaldesc globals, in `referencedUnits`.
   Note: a wrapper-headed unit can hold its target as a member (the target had not been placed
   when the wrapper's unit was cut): 8 of Bench's 3,806 wrapper-headed units do (counted from the
   baseline unit log). Such a unit holds real code and must stay speculable; the rule applies to
   units whose members are all wrappers.
2. **`02-wrappers+calls`**: method 1 + follow only direct-call references (`Call` edges; no
   closure-creation, data or global-initialiser references, i.e. no `Address`/`CallMismatch`
   edge and no path through a global). Facts: `outKind`, as above.
3. **`03-wrappers+applied+cold`**: method 1 + follow a closure-creation reference only where the
   closure is applied (applied locally, passed to a higher-order kernel op, or passed to a callee
   that applies that parameter, by a fixpoint) + drop references inside `case` arms that end in a
   crash or build an error value. Facts: eco dialect only (`eco.papCreate` uses, `eco.papExtend`,
   `eco.case` arms, `Eco_Kernel_Crash_crash*` calls, constructor names); computed before the
   pipeline, carried by function name to the graph build. "Builds an error value" can only mean
   constructors whose names say so (`Err`, `*Error*`), the study's proxy; nullary constructors are
   numbered constants and invisible.
4. **`04-wrappers+depth`**: method 1 + any reference at distance 1 from called code, direct calls
   only beyond distance 1. Facts: `outKind` and the scheduler's `Offer::depth`.
5. **`05-depth+near-wrappers`** (inserted by the master on 2026-12-18 after 01 and 04 failed D3
   hello/run:opt because the wrapper-only units Hello calls right after main were lowered on demand):
   method 4 + a wrapper-only unit that a published unit (first-called, start-up, or a seed: distance 0)
   refers to directly (one reference from its members, including through a closure's evaluator-descriptor
   global) is offered at depth 1 with its target; wrapper-only units reached only from speculated-but-not-
   called units stay transparent. The queue order of these wrapper jobs relative to the depth-1 targets is
   chosen on the development set. Facts: the unit log's graph and the plan's member names.
5b. **`05b-depth+near-wrappers-narrow`** (inserted by the master on 2026-12-18 after 05 passed but gave
   back most of 04's E1 gain: on the compiler ~16.6 k near wrappers, 93 % never called, ranked first,
   crowded out real code): method 5 narrowed so Hello keeps what it needs while large programs do not
   flood the queue. Candidates, chosen on the development set only: (i) generic `__closure_wrapper_*`
   near wrappers only, (ii) near wrappers ranked below the depth-1 targets or interleaved, (iii) a
   budget (first N calls / T ms / at most K per published unit), only if (i)/(ii) do not suffice and
   N/T/K can be justified from dev data. One combined rule, frozen before the evaluation stage. Any new
   constant is named in `EcoSpeculation.h` with how it was chosen. Folder
   `spec-predict-loop/05b-depth-near-wrappers-narrow/`.
6. **`06-best+defer-large`**: the best passing method so far + defer (not exclude) large units
   reached only through conditional calls until smaller candidates are done. Facts: `Unit::ops`
   (plan); "conditional" = the call is not certain to run in its caller (the planner's
   `certainCallees` already computes the certain ones; any reference that is not merged into the
   unit is, by construction, conditional or not a call). Note: this changes ORDER, not the set, so
   it can only matter while the queue is non-empty at the quiet stop; D2's unit logs show whether
   it did. "Best so far" = the passing method with the lowest E1 wasted CPU at the time; if none
   passed, `ref`.
7. **`07-best+score-rank`**: the best passing method so far + order the speculative queue by a
   fixed scoring model over reference features (edge kind, target kind and size, distance;
   weights as constants in `eco-run`). The study's logistic model was fitted on the self-build
   (`plans/eco-run-static-speculation-prediction.md` 4.4): to keep the evaluation set held out,
   its weights must be refitted on development-set unit logs only (Bench, Hello), or taken from the
   study's Bench-trained model (`expr-parser`, AUC 0.76 on the self-build). Features from the eco
   dialect (closure use, arm context) carry the same cost as method 3.

## 9. Programs considered for the evaluation set

| candidate | decision |
|---|---|
| the compiler, self-build (E1, E2) | kept: 74,265 units, 14,420 first-called, 143 s |
| the compiler, `make --optimize` of Bench (E3) | added: a second, different job of the big guest on a 6,650-unit project |
| the compiler, `make --optimize` of Hello (E3) | kept as a short extra (about 9,040 first calls, error-free path) |
| Bench under eco-run | development set (D1, D2, D3); not held out |
| `examples/system` (Hello, Cat, Ls, Nl) | Hello in D3 only; the others are a few hundred lines and touch little code |
| `examples/system` servers (HttpEcho, TcpEcho, Ws*, TlsGet, UdpEcho) | rejected: need a peer or the network, not deterministic headless |
| `examples/cpp-ports` | rejected: needs its C++ host; 283 lines |
| E2E test programs (`test/elm`, `test/eco-elm`, `test/eco-system`, `test/stress-elm`, `test/eco-mlir`, ...) | rejected: each program is one test of a few hundred lines; the largest files are wide-record or data fixtures (`WideRecord1100Test.elm`, `StreamCodecFixture.elm`: base64 data) that are large to compile but run little code |
| `test/eco-run-probes` | rejected: three tiny probes (sleep, flood, streams) |
| the compiler's elm-test suite (`compiler/tests`, 575 files) | rejected: runs under node with elm-test-rs; there is no native runner |
| tensor / MAX examples | not in this tree (`spikes/` does not exist) |

No substantial program other than the compiler and Bench exists that runs headless and
deterministically; adding one is a separate task (a candidate: a native runner for a slice of
`compiler/tests`, which would reach much of the compiler's code without being the compiler's main).

## 9a. Harness change log

- **2026-12-17, found by 01-wrappers (first full eval run).** E3's stdout digest held the
  compiler's `Bench ───> <--output path>` / `Hello ───> ...` line, and that path is
  `/tmp/ecorun/predloop/<id>/work/run/*.mlir`, so no id but `00-setup` could ever match the
  expected digest (both E3 rows failed with identical output files; the stdouts differed in that
  line only). Fix: `filt_out` in `spec-predict-startup.py` replaces the row's `$F/work/run` with
  `{tmp}` before hashing. The two E3 entries of `predloop-inputs/expected-digests.txt` were
  recomputed from the setup's own raw stdout (`/tmp/ecorun/predloop/00-setup/st/*.out`) with the
  fixed filter: make-bench `9850f52598d35a14`, make-hello `2ebbf414c8fc2c69` (the old values are
  kept in a comment there). The D3 digests are unchanged (no path in those outputs; rechecked on
  01-wrappers' raw files). Measurement method, inputs, flags and timings are unchanged; only E3
  (the leg that failed) was re-run for 01-wrappers.

- **2026-12-18, found by 05b-depth-near-wrappers-narrow (before any row).** `check_id` in
  `spec-predict-common.sh` accepted only `NN-name`, so the master's id `05b-...` was refused. Fix: the
  pattern is now `^[0-9][0-9][a-z]?-[a-z0-9+.-]+$` (an optional letter after the number). No row had
  been measured; nothing re-run. No other script parses the id.

- **2026-12-18, after the loop finished (not found by a method).** eco-run's default level became
  -O0, as `eco`'s dev mode, with `--optimize` for -O2 (plans/eco-run-jit-09-cli.md). Every
  eco-run command of the harness that relied on the old default now names -O2, so the rows keep
  measuring what they measured: `spec-predict-peak.sh` (D1 o2 and p4: `--no-cache -O2`),
  `spec-predict-probe.sh` (D2: `-O2` first), `spec-predict-selfbuild.sh` (E1 and E2: `-O2` before
  the row's flags, so E2's `-O0` still wins) and `spec-predict-startup.py` (D3 opt and E3 rows:
  `-O2`; dev rows keep `-O0`). The commands are those the recorded rows ran under the old default;
  nothing was re-run.

## 10. Summary table (one row per method; the BASELINE row first)

E1 = compiler self-build -O2 (mean of 2 runs); wasted = speculative CPU-s on units never called;
D1 = jit-core geomean vs AOT; D3 = no-regression check; json = Bench json-long speculative units /
CPU-s / used.

| id | E1 wall s | E1 spec units / unused | E1 spec CPU-s / wasted | E1 lazy pauses s | E2 -O0 wall s | E3 make-bench wall s / wasted CPU-s | D1 | D3 | json-long spec / CPU-s / used | D2 sum of 10: spec / unused / wasted CPU-s | outputs | verdict |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 00-baseline | 143.02 / 143.29 (mean 143.16) | 36,904 / 27,628; 36,940 / 27,626 | 215.3 / 116.5; 215.2 / 116.5 | 64.3 / 64.3 | 147.72 | 89.0 / 118.3 (setup) | 1.071 | (reference) | 478 / 3.79 / 51 | 3,742 / 3,218 / 14.74 (setup) | identical | reference |
| 01-wrappers | 136.19 / 134.16 (mean 135.18) | 17,409 / 8,617; 17,412 / 8,612 | 186.1 / 78.3; 182.9 / 77.2 | 56.4 / 56.2 | 144.59 | 82.1 / 81.6 | 1.071 | FAIL: hello/run:opt exit 0.206 > 0.192, first 0.194 > 0.189 | 311 / 3.70 / 37 | 1,542 / 1,152 / 14.00 | identical (E3 after the 9a harness fix) | FAIL (D3) |
| 02-wrappers-calls | 150.48 / 149.33 (mean 149.91) | 13,889 / 5,921; 13,939 / 5,891 | 156.4 / 60.1; 156.2 / 59.7 | 72.4 / 71.9 | 150.85 | 95.8 / 63.9 | 1.032 | FAIL: hello/run:dev, hello/run:opt (exit 0.217 > 0.192, first 0.204 > 0.189), bench/list:opt, bench/ep1:opt (exit 2.648 > 2.516) | 96 / 1.46 / 34 | 1,006 / 635 / 6.75 | identical | FAIL (E1 wall, D3) |
| 03-wrappers-applied-cold | 143.67 / 142.69 (mean 143.18) | 14,907 / 6,688; 14,884 / 6,745 | 161.6 / 64.4; 161.4 / 64.6 | 66.3 / 66.5 | 148.32 | 90.7 / 69.3 | 1.046 | FAIL: hello/run:dev, hello/run:opt (exit 0.220 > 0.192, first 0.206 > 0.189), bench/list:opt, bench/ep1:opt (exit 2.752 > 2.516) | 139 / 2.21 / 29 | 1,399 / 1,098 / 16.06 | identical | FAIL (D3) |
| 04-wrappers-depth | 138.63 / 137.33 (mean 137.98) | 16,070 / 7,596; 16,117 / 7,623 | 175.9 / 71.1; 173.9 / 69.9 | 60.5 / 59.6 | 145.72 | 85.7 / 74.6 | 1.052 | FAIL: hello/run:opt exit 0.195 > 0.192 (first 0.183 ok); other 5 probes pass | 279 / 3.82 / 37 | 1,421 / 1,049 / 13.60 | identical | FAIL (D3) |
| 05-depth-near-wrappers | 142.09 / 140.52 (mean 141.31) | 32,074 / 23,483; 32,045 / 23,447 | 204.3 / 109.5; 202.4 / 107.3 | 64.0 / 63.6 | 146.08 | 90.0 / 112.8 | 1.067 | PASS (hello/run:opt exit 0.188 <= 0.192, first 0.178 <= 0.189; all 6 pass) | 449 / 3.71 / 55 | 3,387 / 2,833 / 12.88 | identical | PASS |
| 05b-depth-near-wrappers-narrow | 139.55 / 139.31 (mean 139.43) | 29,418 / 20,880; 29,452 / 20,863 | 198.4 / 101.8; 197.4 / 100.7 | 62.1 / 61.9 | 146.48 | 88.7 / 107.1 | 1.061 | PASS (hello/run:opt exit 0.190 <= 0.192, first 0.180 <= 0.189; all 6 pass) | 344 / 3.70 / 52 | 2,350 / 1,831 / 14.05 | identical | PASS |
| 06-best-defer-large | 141.97 / 141.26 (mean 141.62) | 29,478 / 20,834; 29,459 / 20,822 | 199.2 / 102.0; 200.3 / 102.5 | 62.5 / 63.0 | 147.42 | 89.1 / 105.8 | 1.057 | PASS (hello/run:opt exit 0.186 <= 0.192, first 0.176 <= 0.189; all 6 pass) | 368 / 3.76 / 53 | 2,358 / 1,850 / 14.25 | identical | PASS (base 05b; wasted 102.3 vs 05b 101.3: tie band, 05b wins on wall) |
| 07-best-score-rank | 142.70 / 140.69 (mean 141.69) | 29,345 / 20,876; 29,424 / 20,896 | 201.3 / 103.3; 202.6 / 104.2 | 62.7 / 62.6 | 147.98 | 89.7 / 107.9 | 1.075 | FAIL: hello/run:opt exit 0.1923 > 0.1917 (by 0.6 ms; first 0.182 ok); other 5 probes pass | 339 / 3.87 / 49 | 2,172 / 1,663 / 14.08 | identical | FAIL (D3; base 05b; wasted 103.8 vs 05b 101.3, would not have ranked) |

## 11. Winner (2026-12-18)

By the verdict rule the winner is **05b-depth-near-wrappers-narrow**: of the passing methods (05, 05b,
06) it has the lowest E1 wasted CPU (101.3 CPU-s; 06's 102.3 is in the tie band and loses on wall,
141.62 against 139.43 s). Against the baseline it saves 3.7 s of self-build wall (2.6 %) and 15.2
CPU-s of waste (13 %).

04-wrappers-depth is better on every measure but one (E1 137.98 s, wasted 70.5 CPU-s, D1 1.052) and
fails only hello/run:opt exit, by 3 ms. Choosing it means relaxing that probe; that is the user's call.

What the loop showed:
- Only changes to WHICH units enter the queue move the waste; order changes (06, 07) do not, because
  each first call's queue mostly drains before the quiet stop.
- Cutting the set beyond wrapper transparency (02, 03) costs wall time and start-up on the compiler.
- Wrappers decide Hello's start-up: the 7 small wrappers called right after main must be speculated.
- Rules fitted on Bench carry over to the compiler only partly (05b's cap, 07's weights).
