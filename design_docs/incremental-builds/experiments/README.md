# Experiment artifacts (incremental builds, 2026-10-06)

The experiments ran in a bootstrapped **copy** of the tree (`/tmp/inc-exp/repo`). None of these
changes are applied to the repository's source. Every instrumentation switch is env-gated and off
by default.

| File | Used by | What it is |
|---|---|---|
| `build-eco.sh` | all | Builds a unified `eco` from a modified `compiler/src` copy, with a machine-wide `flock` around heavy steps |
| `time-compile.sh` | X5 | Times a compiler binary compiling the compiler's own source to MLIR, cold |
| `x45-ecosplit-module-policy.patch` | X3 (R4), X4, X5 | `EcoSplit.cpp`: `ECO_SPLIT_POLICY=module\|module-req`, `ECO_SPLIT_MAX_THREADS`, `ECO_SPLIT_PART_STATS`. `EcoCapHoistPlan.cpp`: `ECO_EXP_CAP_XMOD`. New `Passes/ExpModuleOf.h`. |
| `x45-run-lowering.sh` | X4, X5 | Runs `eco-boot-native` on the Stage 7a MLIR with a partition policy |
| `x6-festats-timers.diff`, `x6-run.sh` | X6 | Typed-graph-load and assign timers, plus phase offsets in `--stats`; the cold/warm/edit runner |
| `x12-inc-census.diff`, `x12/` | X1, X2 | `Compiler/GlobalOpt/IncCensus.elm` (`ECO_INC_CENSUS`); analysis scripts, edit diffs, result tables |
| `x3-restrictions.diff`, `x3/` | X3 | `ECO_EXP_R1/R2/R3` and `Compiler/GlobalOpt/IncOwner.elm`; timing table and scripts |
| `x7-owner-census.diff`, `x7-counterexample/` | X7 | `ECO_INC_OWNER_CENSUS` in the solver engine; the two-module settles counterexample |
| `x7c-settle-ablation.diff`, `x7c/` | X7c | X7b's census plus `ECO_EXP_SETTLE=global\|spanTop\|off` (option (b) gate). `x7c/make_edits.py` builds edits e1-e14; `mlir_funcs.py` is the name-normalized per-function MLIR diff; `step3_analyze.py` the churn analysis; `gatecheck.py` verifies the gate. Results: `step3-table.tsv`, `step3-result.json`, `step1/*.json`, `gatecheck.report.txt`, `added-functions.mlir.txt`. Scripts carry `/tmp/x7k` paths. |
| `x7b-owner-census.diff`, `x7b/` | X7b | X7's census ported to master `7d2b5e8` (2026-12-06) plus rule K (ownership by key), owner validity, per-owner reachability, settle consumers. `x7b/INSTRUMENTATION.md` documents the dump and the rules; `x7b/analyze.py` is the offline analysis; `x7b/*.report.txt` are the raw reports. |
| `x8-repeat-mode.diff` | X8 | `ECO_EXP_REPEAT`, `_GC`, `_EDIT` and `_RETAIN` repeat mode in `Terminal/Make.elm` |
| `x13-factdb/` | X13 | Standalone Python + SQLite prototype: `elmfacts.py` (source-level facts), `factdb.py` (lattices, law/strata checks), `globalphase.py` (strata and slices), `run_x13.py` (baseline, 11 edits × 17 naming configurations, contract, determinism and locality checks). Writes to `/tmp/x13-factdb/`. |
| `x14-forward-delta/` | 13 (2026-12-27) | Reports, test compiler, replay engine and channel cases for running the global phase on a change. See its `README.md` |
| `x15-unit-relations/` | 14 (2026-12-27) | Reports, test programs, random-edit generator and scripts for the list of relations between units. See its `README.md` |
| `x16-spooky-cures/` | 15 (2026-12-27) | Patches, reports, test programs and bug programs for the cures of the spooky relations. See its `README.md` |
| `x17-work-skipping/` | plans/per-module-work-skipping.md (2026-12-29) | Reports, prototype diffs and scripts for skipping unchanged work after an edit. See its `README.md` |
| `names-locality/` | Part 01 steps N8, N9 (2026-12-21) | `locality.py`: the R4 names-locality gate. Builds a compiler source tree and each fixture with `names.dump` (and `names.monoKeys` for per-definition change detection), then reports names removed, added and moved by owner and fails on a moved name whose owner's input did not change, except the gaps listed in `gaps.tsv`. `fixtures/`: six patches against `compiler/src`: e1 new function with a lambda, e2 lambda added beside siblings, e3 body edit, e4 new generic instance, e5 new constructor, and e6 lambda added before a sibling in the same scope (the N9 gap that remains, listed in `gaps.tsv`). Also takes `x12:eN` (only e1, e7 still apply), `x13:eN` (all apply; e4 needs `--debug`, so it is not comparable) and `tree:<dir>`. Results are in plans/incremental-front-end-01-stable-names.md. Unlike the rows above, this one runs against the live tree's compiler. |
| `inliner-bug-repro/` | (side finding) | Reproduces `lookupVar: unbound variable mono_inline_…` in the stock compiler |

The large raw data (e.g. the 1.1 GB X1 census) stayed in `/tmp/inc-exp/results/`, which is not
persistent.
