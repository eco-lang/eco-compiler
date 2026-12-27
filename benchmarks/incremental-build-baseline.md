# Incremental build baseline: the compiler built and started under the JIT

Baseline for `plans/incremental-build-costs-00-master.md`, taken 2026-12-26.

**Machine:** Intel Xeon 6521P, 24 CPUs, 15 GB RAM, in a container. Numbers from another machine
are not comparable with these.

**Tree and executables:** the tree of 2026-12-26 with part 06 of the front-end series in
(`eco-run` lowers in parts by default). `build/` was deleted, configured again with
`cmake --preset build`, and `eco` (328.7 MB, linked by CMake) and `eco-run` built by
`cmake --build build --target eco eco-run`: 20 min 38 s, peak memory 11.6 GB.

**What was run.** `eco run` cannot build the compiler, because it has no `--kernel-package` flag.
So each run is the two steps `eco run --optimize` performs, timed one after the other:

    eco make --optimize --stats --kernel-package eco/compiler \
        --local-package eco/kernel=<tree>/eco-kernel --local-package eco/system=<tree>/system-kernel \
        --output=out.mlir src/Terminal/Main.elm
    eco-run --optimize --cache-dir=eco-stuff/0.3.0/jit-cache --program-name=src/Terminal/Main.elm \
        --report-lowering --verbose out.mlir -- --version

The project is a copy of `compiler/src` with `compiler/cmake/bootstrap/build-kernel/elm.json`. A
private `ECO_HOME` was filled by one build that is not timed, so no run downloads or compiles a
package. The one-minute load was under 1.0 before every run. Three runs of each row; the tables
give the lowest and highest.

| Row | Starts from |
|---|---|
| Cold | no `eco-stuff` folder (so no front-end caches and no JIT cache) |
| Nothing changed | the `eco-stuff` the first cold run left |
| Small edit | the same, with `test/incremental/edits/nl-e1.patch` applied (one private body) |

Scripts and every log: `local-dev/incremental-baseline-2026-12-26/` (`drive.sh`, `measure.sh`).

## The whole run

Seconds. "To `main`" is the front end's wall time plus `eco-run`'s "process start to guest main".

| | Cold | Nothing changed | Small edit |
|---|---|---|---|
| Front end, source to bundle | 100.0 to 102.1 | 23.4 to 23.7 | 28.3 to 29.0 |
| `eco-run`, start to `main` | 7.5 to 8.0 | 1.31 to 1.36 | 3.19 to 3.22 |
| `eco-run`, `main` to exit | 0.55 to 0.58 | 0.55 to 0.57 | 0.16 to 0.17 |
| **Edit to `main`** | **107.8 to 109.6** | **24.7 to 25.1** | **31.5 to 32.2** |
| **Whole run** | **108.3 to 110.2** | **25.2 to 25.7** | **31.7 to 32.4** |
| Front end's share of the whole run | 92 % | 93 % | 89 to 90 % |
| Peak memory, front end | 10.0 to 11.0 GB | 6.6 GB | 7.8 to 8.0 GB |
| Peak memory, `eco-run` | 3.6 GB | 1.5 GB | 1.6 GB |

## Front end, by phase

Seconds, from `--stats`. The last column names the part of the series that targets the row.

| Phase | Cold | Nothing changed | Small edit | Part |
|---|---|---|---|---|
| Dependency check | 0.42 to 0.43 | 0.20 to 0.23 | 0.23 to 0.24 | 07 |
| Parse, check, build | 25.5 to 26.7 (325 modules) | 0.09 to 0.10 (none) | 2.2 (5 modules) | 01, 02, 06 |
| Typed graph load, which holds the hash of the executable | 3.9 to 4.6 | 1.2 | 1.6 | 08 (about 0.55 of it) |
| Id assignment | 4.0 to 4.6 | 3.8 to 4.1 | 3.7 to 4.0 | 03 |
| Pre-mono passes | 0.46 to 0.63 | 0.49 | 0.45 to 0.46 | |
| **Monomorphization** | 46.1 to 47.4 | 7.4 to 7.5 | 9.8 to 10.1 | |
| - state file: load | none | 1.9 to 2.0 | 1.8 to 1.9 | 04 |
| - work loop | 27.9 to 28.7 | 1.3 | 1.3 | 04 |
| - state file: write | 5.1 to 5.3 | 0.01 | 2.4 to 2.5 | 04 |
| - contributions | 0.96 to 0.98 | 1.0 | 1.0 | |
| - merge, prune, naming | 2.2 | 1.8 | 1.8 | |
| Representation | 2.0 to 2.1 | 2.0 | 2.0 to 2.1 | |
| Inline and simplify | 0.79 to 0.84 | 0.77 to 0.78 | 0.78 to 0.79 | |
| Global optimization | 2.8 | 2.6 | 2.6 to 2.9 | |
| **MLIR code generation** | 12.0 to 12.3 | 4.3 | 4.2 to 4.5 | |
| - slices | 2.2 | 2.1 to 2.2 | 2.1 to 2.2 | (05 changes what they cover) |
| - cache lookup | 0.13 | 0.54 to 0.60 | 0.53 to 0.58 | 09 |
| - cache replay | 0 | 0.35 to 0.38 | 0.34 to 0.38 | |
| - encoding (descriptor pool and link unit when warm) | 5.5 to 5.6 | 0.46 | 0.47 to 0.51 | 09 |
| - trailer generation | 0.21 | 0.23 to 0.24 | 0.23 to 0.24 | |
| - node generation | 1.5 to 1.6 | 0 | 0.01 | |
| - cache write | 1.3 to 1.5 | 0 | 0 to 0.01 | 09 |
| Sweep of the store | 0.12 to 0.17 | 0 | 0.10 to 0.13 | 09 |
| Units from the cache, of 554 | 0 | 554 | 552 | |
| State records taken, of 57,127 | none | 57,127 | 57,125 | |

**The hash of the executable** has no timer of its own. On a project of three modules, built a
second time with nothing changed, the whole build takes 0.87 s and "typed graph load" 0.57 s of it,
which is the hash of the 328.7 MB `eco` but for a few milliseconds.

## `eco-run`, by phase

Seconds, from `--report-lowering` and `--verbose`.

| | Cold | Nothing changed | Small edit |
|---|---|---|---|
| Whole process | 8.1 to 8.6 | 1.88 to 1.91 | 3.35 to 3.38 |
| Start to `main` | 7.5 to 8.0 | 1.31 to 1.36 | 3.19 to 3.22 |
| Fragments taken from the cache, of 587 | 0 | 587 | 585 |
| Program set | miss | loaded | miss |
| Lowering in parts | 4.8 to 4.9 | in the background | 1.65 to 1.66 |
| - parse | 0.43 | 0.06 | 0.06 |
| - early passes | 0.46 | 0 | 0.01 |
| - late passes, or loading the lowered fragments | 2.5 to 2.6 | 0.57 to 0.60 | 0.64 to 0.66 |
| - splice | 0.18 | 0.17 | 0.16 |
| - link step | 0.47 to 0.48 | 0.43 | 0.41 to 0.42 |
| - whole-program passes | 0.38 to 0.40 | 0.23 to 0.24 | 0.24 to 0.25 |
| Data unit | 2.3 to 2.6 | 0.99 to 1.03 | 1.22 to 1.24 |
| Unit plan | 0.16 | from the program set | 0.11 |
| Engine creation | 0.09 to 0.10 | 0.04 | 0.08 |
| Units compiled or linked after `main` (130) | 0.43 to 0.51 | 0.49 to 0.51 | 0.06 to 0.07 |

## What it shows

- The front end is about nine tenths of the wait, in every row.
- After a small edit the back end reaches `main` in 3.2 s. Its two largest parts are lowering in
  parts (1.65 s, with 585 of 587 fragments from the cache) and the data unit (1.2 s).
- The front-end times agree with the ones the series' research took on this machine the same day
  with a compiler made by `eco make --output=<exe>`: no edit 23.9 s, cold 102.5 s. That research
  recorded 30.6 s for `nl-e1` with a cache lookup of 1.6 s; the three runs here give 28.3 to 29.0 s
  and a lookup of 0.53 to 0.58 s, so the slow lookup was not repeated.
- The spread over three runs is under 3 % for every wall time.

## Progress during the series

One run each, taken with nothing else running on the same machine (Intel Xeon 6521P, 24 CPUs,
15 GB RAM, container). The compilers are made from the working tree by `eco make --output=<exe>`
(138.6 MB, no build id), so the row "before" is retaken with a compiler of that kind from the
untouched tree and is the one to compare with, not the tables above. Only the front end is timed
(`eco make --optimize --stats` to an MLIR bundle of the compiler's frozen source,
`local-dev/incremental-dev/self.sh` with `MEASURE=1`). Each incremental build starts from the caches
of a clean build by the same compiler. Every bundle equals that of a clean build by the compiler of
before the series.

### 2026-12-26: parts 01, 02 and 03

Wall seconds, with peak memory in GB in brackets.

| Build | Before | Parts 01 + 02 | Parts 01 to 03 |
|---|---|---|---|
| Clean | 99.4 (10.5) | 99.4 (10.5) | 92.4 (6.1) |
| Nothing changed | 23.1 (6.8) | 23.0 (6.8) | 19.3 (2.3) |
| `nl-e1`, a private edit in a leaf | 27.7 (8.3) | 25.9 (8.3) | 22.2 (3.8) |
| `x12-e6`, a private edit in a module with 151 importers | 42.1 (8.5) | 22.9 (6.8) | 19.2 (2.3) |
| `x13-e3`, an interface change seen by 151 importers | 44.2 (9.2) | 45.7 (9.5) | 39.7 (5.2) |

Modules compiled: `nl-e1` 5, 1, 1; `x12-e6` 152, 1, 1; `x13-e3` 152 in all three. Over the 27
corpus edits the sum falls from 790 to 382 with part 02.

Phases, in seconds, of the build after `nl-e1`:

| Phase | Before | Parts 01 + 02 | Parts 01 to 03 |
|---|---|---|---|
| Parse, check, build | 2.1 | 0.12 | 0.12 |
| Typed graph load | 1.2 | 0.95 | 0.96 |
| Id assignment | 3.7 | 4.2 | 0.39 |
| Monomorphization | 9.9 | 9.7 | 9.7 |
| MLIR codegen | 4.3 | 4.3 | 4.3 |

On the clean build, id assignment goes from 4.9 s to 0.42 s and typed graph load from 3.4 s to
3.8 s (every module is now decoded once).

### 2026-12-26: parts 08 and 09 (FP1 to FP4)

The compilers of these rows have no build id, so part 08 shows here only through its fallback (the
executable is mapped, not read). "To 08" is parts 01, 02, 03 and 08; "to 09" adds FP1 to FP4 of
part 09. Wall seconds, with peak memory in GB in brackets.

| Build | To 08 | To 09 (FP1 to FP4) |
|---|---|---|
| Clean | 93.1 (8.4) | 94.2 (7.7) |
| Nothing changed | 19.4 (2.3) | 18.4 (2.3) |
| `nl-e1` | 21.9 (3.8) | 21.0 (3.8) |
| `nl-e5`, 31 modules, changes the descriptor pool | 33.2 (4.2) | 32.5 (4.3) |
| `x12-e4`, 24 modules, changes the descriptor pool | 45.1 (4.2) | 46.3 (4.2) |
| `x12-e6` | not taken | 18.3 (2.4) |
| `x13-e3` | not taken | 39.8 (5.0) |

Phases of MLIR codegen, in seconds:

| Phase | Nothing changed, to 08 | to 09 | `nl-e1`, to 08 | to 09 |
|---|---|---|---|---|
| MLIR codegen, whole | 4.2 | 3.5 | 4.2 | 3.5 |
| Slices | 2.1 | 2.1 | 2.1 | 2.1 |
| Cache lookup | 0.59 | 0.39 | 0.53 | 0.37 |
| Cache replay | not read | not read | not read | 0.32 |
| Encoding | 0.46 | 0.00 | 0.47 | 0.02 |
| Trailer | 0.23 | 0.23 | 0.22 | 0.22 |
| Store sweep (after the phases) | does not run | does not run | 0.11 | 0.13 |

Typed graph load with nothing changed is 0.86 s in both, against 0.95 s before part 08. Units found
in the cache after `nl-e1`: 584 of 586, the 32 units of the descriptor pool among them (before part
09 the pool was made again in every build). After `x12-e4` no pool unit is found, and that build is
no faster.

### 2026-12-26: part 04

"To 09" is the row of the table above; "to 04" adds part 04 (the state file in sections). Wall
seconds, with peak memory in GB in brackets.

| Build | To 09 | To 04 |
|---|---|---|
| Nothing changed | 18.4, 18.4 (2.3) | 18.7, 18.8 (2.4) |
| `nl-e1` | 21.0 (3.8) | 19.4 (2.3) |
| `nl-e5` | 32.5 (4.3) | 30.9 (2.7) |
| `x12-e4` | 46.3 (4.2) | 44.8 (3.2) |
| `x13-e7`, an interface change seen by 151 importers | 39.4 (5.8) | 37.3 (5.6) |

The state file, in seconds:

| | Nothing changed, to 09 | to 04 | `nl-e1`, to 09 | to 04 |
|---|---|---|---|---|
| Load | 1.9 | 2.3 | 1.9 | 2.4 |
| Write | 0.00 | 0.00 | 2.2 | 0.14 |

After `nl-e1`, 408 of the file's 411 sections are copied as bytes. The file is 21.4 MB. The
build with nothing changed is 0.4 s slower, as the plan expected and the user accepted.

### 2026-12-27: parts 07, 06 and 05 (the series as built)

"To 07" adds part 07 (content-hashed sources), "to 06" adds part 06 (per-name dependencies), and
"to 05" adds part 05 (layouts in slices) and is the compiler of the finished tree. "Before" is the
compiler of the untouched tree. Wall seconds, with peak memory in GB in brackets. Two figures in
one cell are the first and the last build of the same run.

| Build | Before | To 04 | To 07 | To 06 | To 05 |
|---|---|---|---|---|---|
| Clean | 99.4 (10.5) | not taken | not taken | not taken | 94.9 (6.2) |
| Nothing changed | 23.1 (6.8) | 18.7, 18.8 (2.4) | 18.7, 19.3 (2.3) | 19.0, 19.1 (2.4) | 18.8, 18.8 (2.4) |
| `nl-e1` | 27.7 (8.3) | 19.4 (2.3) | 19.2 (2.5) | 19.2 (2.5) | 19.2 (2.5) |
| `nl-e5` | 39.5 (9.2) * | 30.9 (2.7) | not taken | 21.5 (2.5) | 19.9 (2.4) |
| `x12-e4` | 54.4 (9.5) * | 44.8 (3.2) | not taken | 43.8 (3.5) | 45.1 (3.4) |
| `x12-e6` | 42.1 (8.5) | not taken | not taken | not taken | 18.7 (2.4) |
| `x13-e3` | 44.2 (9.2) | not taken | 38.5 (5.2) | 19.7 (2.5) | 19.2 (2.5) |
| `x13-e7` | 44.4 (9.3) * | 37.3 (5.6) | not taken | 19.0 (2.3) | 18.9 (2.3) |

\* Taken with the compiler of part 01 during its 27-edit check, with other work on the machine, so
indicative only. Part 01 does not change what these three edits compile.

Modules compiled, and units of the MLIR fragment cache not found:

| Edit | Before | To 04 | To 06 | To 05 |
|---|---|---|---|---|
| `nl-e5` | 33 modules, 118 units | 31, 119 | 2, 119 | 2, 7 |
| `x12-e4` | 24, 140 | 24, 172 | 21, 172 | 21, 172 |
| `x13-e3` | 152, 1 | 152, 1 | 2, 1 | 2, 1 |
| `x13-e7` | 159, 0 | 152, 0 | 3, 0 | 3, 0 |

(The unit counts of "before" are of 554 units; from part 09 the 32 units of the descriptor pool are
counted too, and `x12-e4` changes the pool.) Over the 27 corpus edits the sum of modules compiled is
790 before the series, 382 from part 02 and 51 with part 06. No edit's count of units not found is
higher with part 05 than before it.

Phases, in seconds, with the compiler of the finished tree:

| Phase | Clean | Nothing changed | `nl-e1` | `nl-e5` | `x12-e4` | `x13-e3` | `x13-e7` |
|---|---|---|---|---|---|---|---|
| Parse, check, build | 26.8 | 0.12 | 0.15 | 0.33 | 9.9 | 0.16 | 0.25 |
| Typed graph load | 3.6 | 0.83 | 0.85 | 0.82 | 1.9 | 0.84 | 0.84 |
| Id assignment | 0.41 | 0.41 | 0.40 | 0.42 | 0.37 | 0.40 | 0.39 |
| Monomorphization | 43.9 | 7.7 | 7.8 | 8.0 | 19.5 | 7.8 | 7.7 |
| MLIR codegen | 12.7 | 3.4 | 3.4 | 3.7 | 7.0 | 3.4 | 3.5 |
| Whole build | 94.8 | 18.8 | 19.2 | 19.8 | 45.0 | 19.2 | 18.9 |

The same phases of `nl-e5` to 04 were 8.2, 1.8, 0.40, 8.1 and 5.9 s, and of `x13-e7` 16.5, 2.7,
0.36, 8.0 and 3.6 s. Part 06 takes away the parse, check and build of the importers; part 05 takes
2.0 s off the MLIR codegen of `nl-e5`. `x12-e4` changes how a widely used type is laid out, so it
recompiles 21 modules and makes 172 units again, and the series does not make it faster than part
04 did.

What is left of a build with nothing changed (18.8 s): monomorphization 7.7 s, of which loading the
state file is 2.3 s; MLIR codegen 3.4 s, of which slicing is 2.0 s; global optimization 2.8 s;
representation 2.0 s; typed graph load 0.83 s; inline and simplify 0.79 s; id assignment 0.41 s;
pre-mono passes 0.39 s; dependency check 0.19 s. The whole-program passes after monomorphization
(representation, inline and simplify, global optimization: 5.6 s) run in full in every build, and no
part of this series touches them.

Part 08 is not seen in these rows: the compilers here have no build id. Its timing with a compiler
that has one waits for the next bootstrap.

## Retake after the series (2026-12-27)

The measurement of the top of this file, taken again on the same machine (Intel Xeon 6521P,
24 CPUs, 15 GB RAM, container) with `eco` and `eco-run` built by CMake from the finished tree
(`cmake --build build --target eco eco-run`: 19 min 6 s for `eco`, peak memory 13.0 GB; `eco-run`
was up to date). `eco` is 330.9 MB and has a linker build id. The workload is the same source the
baseline compiled (`compiler/src` as it was on 2026-12-26), with the same two commands, a private
`ECO_HOME` filled by one untimed build, the one-minute load under 1.0 before every run, and three
runs of each row. In optimized mode the bundles have the same bytes as the baseline's, with no edit
and after `nl-e1`.

Scripts and every log: `local-dev/incremental-retake-2026-12-27/` (`drive.sh`, `measure.sh`,
`summ.py`).

### The whole run, optimized mode

Seconds; lowest to highest of three runs.

| | Cold, before | after | Nothing changed, before | after | Small edit, before | after |
|---|---|---|---|---|---|---|
| Front end, source to bundle | 100.0 to 102.1 | 92.8 to 94.5 | 23.4 to 23.7 | 18.8 to 19.0 | 28.3 to 29.0 | 19.1 to 19.7 |
| `eco-run`, start to `main` | 7.5 to 8.0 | 7.4 to 7.9 | 1.31 to 1.36 | 1.29 to 1.40 | 3.19 to 3.22 | 3.10 to 3.18 |
| `eco-run`, `main` to exit | 0.55 to 0.58 | 0.51 to 0.56 | 0.55 to 0.57 | 0.54 to 0.63 | 0.16 to 0.17 | 0.16 to 0.17 |
| **Edit to `main`** | 107.8 to 109.6 | 100.1 to 102.4 | 24.7 to 25.1 | 20.1 to 20.4 | 31.5 to 32.2 | 22.2 to 22.8 |
| **Whole run** | 108.3 to 110.2 | 100.6 to 102.9 | 25.2 to 25.7 | 20.7 to 20.9 | 31.7 to 32.4 | 22.4 to 23.0 |
| Front end's share of the whole run | 92 % | 92 % | 93 % | 91 % | 89 to 90 % | 85 to 86 % |
| Peak memory, front end | 10.0 to 11.0 GB | 6.0 to 7.1 GB | 6.6 GB | 2.3 GB | 7.8 to 8.0 GB | 2.4 GB |
| Peak memory, `eco-run` | 3.6 GB | 3.5 to 3.6 GB | 1.5 GB | 1.5 GB | 1.6 GB | 1.5 to 1.6 GB |

By the middle of each range the whole run is 7 % shorter cold, 18 % shorter with nothing changed and
29 % shorter after the small edit. `eco-run` is unchanged, as expected: the series does not touch it.

### Front end by phase, optimized mode

| Phase | Cold, before | after | Nothing changed, before | after | Small edit, before | after | Part |
|---|---|---|---|---|---|---|---|
| Dependency check | 0.42 to 0.43 | 0.27 to 0.35 | 0.20 to 0.23 | 0.15 to 0.26 | 0.23 to 0.24 | 0.14 to 0.24 | 07 |
| Parse, check, build | 25.5 to 26.7 | 26.5 to 27.4 | 0.09 to 0.10 | 0.12 to 0.14 | 2.2 (5 modules) | 0.15 to 0.16 (1 module) | 01, 02, 06, 07 |
| Typed graph load | 3.9 to 4.6 | 3.5 to 3.6 | 1.2 | 0.73 to 0.76 | 1.6 | 0.67 to 0.79 | 08, 03 |
| Id assignment | 4.0 to 4.6 | 0.42 | 3.8 to 4.1 | 0.40 to 0.41 | 3.7 to 4.0 | 0.39 to 0.41 | 03 |
| Pre-mono passes | 0.46 to 0.63 | 0.34 to 0.38 | 0.49 | 0.38 to 0.42 | 0.45 to 0.46 | 0.39 to 0.41 | |
| **Monomorphization** | 46.1 to 47.4 | 43.7 to 44.1 | 7.4 to 7.5 | 7.7 | 9.8 to 10.1 | 7.8 to 8.1 | |
| - state file: load | none | none | 1.9 to 2.0 | 2.3 | 1.8 to 1.9 | 2.3 to 2.4 | 04 |
| - work loop | 27.9 to 28.7 | 27.0 to 27.3 | 1.3 | 1.2 | 1.3 | 1.2 to 1.3 | |
| - state file: write | 5.1 to 5.3 | 4.7 to 4.8 | 0.01 | 0.00 | 2.4 to 2.5 | 0.14 | 04 |
| Representation | 2.0 to 2.1 | 2.0 | 2.0 | 2.0 | 2.0 to 2.1 | 2.0 | |
| Inline and simplify | 0.79 to 0.84 | 0.79 to 0.80 | 0.77 to 0.78 | 0.80 to 0.82 | 0.78 to 0.79 | 0.80 to 0.81 | |
| Global optimization | 2.8 | 2.7 to 2.8 | 2.6 | 2.8 | 2.6 to 2.9 | 2.7 to 2.8 | |
| **MLIR code generation** | 12.0 to 12.3 | 12.0 to 12.2 | 4.3 | 3.4 to 3.5 | 4.2 to 4.5 | 3.5 to 3.6 | |
| - slices | 2.2 | 2.2 | 2.1 to 2.2 | 2.0 to 2.1 | 2.1 to 2.2 | 2.0 to 2.1 | 05 |
| - cache lookup | 0.13 | 0.14 to 0.15 | 0.54 to 0.60 | 0.40 to 0.41 | 0.53 to 0.58 | 0.38 to 0.42 | 09 |
| - cache replay | 0 | 0 | 0.35 to 0.38 | 0.31 to 0.33 | 0.34 to 0.38 | 0.32 to 0.35 | |
| - encoding | 5.5 to 5.6 | 5.5 | 0.46 | 0.00 | 0.47 to 0.51 | 0.02 | 09 |
| Units from the cache | 0 of 554 | 0 of 586 | 554 | 586 | 552 | 584 | |
| State records taken, of 57,127 | none | none | 57,127 | 57,127 | 57,125 | 57,125 | |

(From part 09 the 32 units of the descriptor pool are counted with the others, so 586 where the
baseline has 554.) Typed graph load with nothing changed falls by about 0.45 s; part 08 expected
about 0.55 s of it from the hash of the executable. Loading the state file is 0.4 s slower, as part
04 expected. The cold build gains only in id assignment and memory: the series aims at incremental
builds.

### `eco-run` by phase, optimized mode

| | Cold, before | after | Nothing changed, before | after | Small edit, before | after |
|---|---|---|---|---|---|---|
| Whole process | 8.1 to 8.6 | 7.9 to 8.5 | 1.88 to 1.91 | 1.87 to 1.95 | 3.35 to 3.38 | 3.27 to 3.34 |
| Start to `main` | 7.5 to 8.0 | 7.4 to 7.9 | 1.31 to 1.36 | 1.29 to 1.40 | 3.19 to 3.22 | 3.10 to 3.18 |
| Fragments from the cache, of 587 | 0 | 0 | 587 | 587 | 585 | 585 |
| Lowering in parts, sum of its steps | 4.5 | 4.3 to 4.6 | 1.5 | 1.5 to 1.6 | 1.5 to 1.6 | 1.5 |
| Data unit | 2.3 to 2.6 | 2.3 to 2.4 | 0.99 to 1.03 | 0.97 to 1.09 | 1.22 to 1.24 | 1.22 to 1.24 |
| Engine creation | 0.09 to 0.10 | 0.09 to 0.10 | 0.04 | 0.04 | 0.08 | 0.08 |
| Units compiled or linked after `main` | 0.43 to 0.51 | 0.43 to 0.47 | 0.49 to 0.51 | 0.48 to 0.57 | 0.06 to 0.07 | 0.07 to 0.08 |

### Dev mode against optimized mode, after the series

The same `eco` and `eco-run` (themselves the optimized build), the same source and rows, but the
workload is built and run as plain `eco run` does: `eco make` and `eco-run` without `--optimize`,
with the caches under `eco-stuff/0.3.0/dev`. No dev-mode run was taken before the series, so this
compares the two modes of the finished tree. The dev bundle is 20.5 MB against 23.7 MB, with 541
units and 47,766 state records against 586 and 57,127.

| | Cold, optimized | dev | Nothing changed, optimized | dev | Small edit, optimized | dev |
|---|---|---|---|---|---|---|
| Front end, source to bundle | 92.8 to 94.5 | 68.0 to 69.2 | 18.8 to 19.0 | 13.9 to 14.1 | 19.1 to 19.7 | 14.2 to 14.3 |
| `eco-run`, start to `main` | 7.4 to 7.9 | 6.8 to 6.9 | 1.29 to 1.40 | 1.26 to 1.31 | 3.10 to 3.18 | 3.03 to 3.06 |
| `eco-run`, `main` to exit | 0.51 to 0.56 | 0.51 to 0.52 | 0.54 to 0.63 | 0.50 to 0.52 | 0.16 to 0.17 | 0.17 |
| **Edit to `main`** | 100.1 to 102.4 | 74.8 to 76.0 | 20.1 to 20.4 | 15.2 to 15.4 | 22.2 to 22.8 | 17.3 to 17.4 |
| **Whole run** | 100.6 to 102.9 | 75.3 to 76.6 | 20.7 to 20.9 | 15.7 to 15.9 | 22.4 to 23.0 | 17.4 to 17.5 |
| Peak memory, front end | 6.0 to 7.1 GB | 5.8 GB | 2.3 GB | 2.2 GB | 2.4 GB | 2.2 GB |
| Peak memory, `eco-run` | 3.5 to 3.6 GB | 3.2 GB | 1.5 GB | 1.4 GB | 1.5 to 1.6 GB | 1.4 GB |

By the middle of each range dev mode's whole run is 25 % shorter cold, 24 % shorter with nothing
changed and 23 % shorter after the small edit. Front-end phases, in seconds:

| Phase | Cold, optimized | dev | Nothing changed, optimized | dev | Small edit, optimized | dev |
|---|---|---|---|---|---|---|
| Parse, check, build | 26.5 to 27.4 | 26.2 to 26.8 | 0.12 to 0.14 | 0.12 to 0.13 | 0.15 to 0.16 | 0.15 |
| Typed graph load | 3.5 to 3.6 | 3.5 | 0.73 to 0.76 | 0.72 to 0.77 | 0.67 to 0.79 | 0.72 to 0.77 |
| Id assignment | 0.42 | 0.40 to 0.41 | 0.40 to 0.41 | 0.38 to 0.39 | 0.39 to 0.41 | 0.37 to 0.39 |
| Pre-mono passes | 0.34 to 0.38 | 0.21 to 0.22 | 0.38 to 0.42 | 0.23 to 0.26 | 0.39 to 0.41 | 0.24 |
| **Monomorphization** | 43.7 to 44.1 | 22.6 to 23.0 | 7.7 | 4.8 | 7.8 to 8.1 | 5.0 |
| - state file: load | none | none | 2.3 | 1.4 to 1.5 | 2.3 to 2.4 | 1.4 to 1.5 |
| - work loop | 27.0 to 27.3 | 11.9 to 12.1 | 1.2 | 1.1 | 1.2 to 1.3 | 1.1 |
| - state file: write | 4.7 to 4.8 | 3.6 to 3.7 | 0.00 | 0.00 | 0.14 | 0.06 to 0.07 |
| Representation | 2.0 | 1.9 to 2.0 | 2.0 | 2.0 | 2.0 | 2.0 |
| Inline and simplify | 0.79 to 0.80 | 0.68 to 0.69 | 0.80 to 0.82 | 0.68 to 0.69 | 0.80 to 0.81 | 0.68 to 0.70 |
| Global optimization | 2.7 to 2.8 | 1.6 to 1.7 | 2.8 | 1.7 | 2.7 to 2.8 | 1.6 to 1.7 |
| **MLIR code generation** | 12.0 to 12.2 | 10.0 to 10.1 | 3.4 to 3.5 | 2.9 | 3.5 to 3.6 | 2.8 to 2.9 |
| - slices | 2.2 | 1.7 | 2.0 to 2.1 | 1.6 | 2.0 to 2.1 | 1.6 to 1.7 |
| - encoding | 5.5 | 4.7 | 0.00 | 0.00 | 0.02 | 0.00 |

Dev mode's gain is nearly all in the front end and nearly all after type checking: monomorphization
(half the time cold, 2.9 s less warm), global optimization (1.1 s less) and MLIR code generation
(0.6 s less warm, 2 s cold). Parsing, checking and loading are the same in both modes. `eco-run`
reaches `main` 0.6 to 1.0 s sooner cold, because it lowers 542 fragments in place of 587, and within
0.1 s of optimized mode when the fragments come from the cache.
