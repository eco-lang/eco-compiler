# String parameter sweeps

Sweeps of eco's four String heap-config settings over the String benchmark pass, with
`benchmarks/string-param-sweep.py`. The settings and their defaults are in `docs/options.md`
("strings / ropes"); what each one decides is in `design_docs/theory/runtime/data-structures.md`.

## How it works

- **One build.** All four settings are read at run time from the heap config JSON that
  `ECO_HEAP_CONFIG` names, so there is no rebuild per variant. The script builds the native
  benchmark binary once (`examples/benchmarks/build/bench-sweep`, Stage 1 then `eco-boot-native`,
  against `build/`) and rebuilds it only when the runtime archives, the benchmark sources,
  eco/system's Elm sources or the Stage 1 compiler are newer (`--rebuild` forces it). Every variant
  runs the same binary, so the code-layout noise that separate builds show here (up to ±15 %) is
  absent between variants.
- **The pass.** Each cell runs the 43 String workloads (`--set string`): the 9 the String
  operations reach directly (`DIRECT` in the script) and 34 they may reach (searches whose haystacks
  are built by appends, parsers, String-keyed containers, Json, Bytes text). `--set direct` runs only
  the 9; `--set utf8` adds four Bytes-text workloads for `utf8_view_min_len`. Each workload runs in a
  process of its own with 3 warm-ups and 11 timed runs (median), under GNU `time` for peak RSS.
- **Controls.** A control cell (the default config) runs first, after every 4 cells
  (`--control-every`) and last. Ratios are against the median of all control runs, so drift over a
  long sweep shows up as spread in the controls. `--repeat N` runs all cells N times, the order
  rotated each time.
- **Validity.** A cell counts only if every workload passed its own result check (`ok`); a setting
  that breaks a String operation shows as `Valid: NO`.
- **Scores.** `gm_all`: geometric mean over the pass of cell median / control median (below 1.000 is
  faster). `gm_direct`: the same over the 9 direct workloads. `worst`: the largest single ratio and
  its workload. `gm_rss`: the geometric mean ratio of peak RSS. Workloads whose control median is
  under 5 ms (`string-search-affix-rope`, at 1-2 ms) are shown but not scored.
- **Results.** `<results_root>/<machine>/<timestamp>__<label>/`, with the root and machine from
  `heap-profile.local.json` (as for `heap-profile.py`, whose helpers the script reuses):
  `report.md`, `summary.tsv`, `runs_raw.tsv` (every workload run), `plan.json`, `configs/`. A
  stopped sweep continues with `--resume-dir <folder>`; `report <folder>` rewrites the report.

## Suggested ranges

The script's defaults (`RANGES`). Values go into the JSON as written; the parser reads `16K` as
16,384, and these settings count UTF-16 code units, not bytes.

| Setting | Default | Range | Why this range |
|---|---|---|---|
| `string_flatten_limit` | 128K | 8K, 16K, 32K, 64K, **128K**, 256K, 512K, 1M | Two octaves either way of the default. Below 16K it also governs `++` (it is then below `string_append_rope_min`); above 128K, `concat`/`join` copy more and ropes get rarer. The cost to watch is memory (`gm_rss`) and copying at large values. |
| `string_append_rope_min` | 16K | 1K, 2K, 4K, 8K, **16K**, 32K, 64K, 1G | 1K is the leaf-merge bound (`kRopeLeafMergeMax`), below which merging stops mattering; 1G turns the rule off, the behaviour before plans/string-native-slow-cases.md, as a reference point. Low values make more ropes (cheaper builds, costlier reads); high values copy more. |
| `string_tiny_slice_limit` | 128 | 0, 16, 32, 64, **128**, 256, 512, 1024 | 0 makes every slice a view. Copies up to 512 units can become UTF-8 leaves (the stack buffer in `tinyFromFlat`); 1024 shows the cost past that. Moves `string-slice-walk`, `split` and the parsers' `getChompedString`. |
| `utf8_view_min_len` | 32 | 0, 8, 16, **32**, 64, 128, 256, 1024 | 0 makes every decoded ASCII run a view. Matters only for text decoded from Bytes: sweep it with `--set utf8`. |

## Procedure

1. **Single-parameter sweeps.** Each parameter alone, the others at their defaults:

       python3 benchmarks/string-param-sweep.py sweep string_flatten_limit string_append_rope_min
       python3 benchmarks/string-param-sweep.py sweep string_tiny_slice_limit
       python3 benchmarks/string-param-sweep.py sweep utf8_view_min_len --set utf8

   Or all four in one folder: `sweep string_flatten_limit string_append_rope_min
   string_tiny_slice_limit utf8_view_min_len`. Read `report.md`: the best value of a parameter is the
   lowest `gm_all` (or `gm_direct`) among valid cells whose `worst` is not a large regression and
   whose `gm_rss` is acceptable. A difference smaller than the spread of the controls is noise;
   re-run the candidates with `--values ... --repeat 3`.

2. **Narrow down.** Around a promising value, sweep finer values:

       python3 benchmarks/string-param-sweep.py sweep string_append_rope_min --values 6K,8K,12K --repeat 3

3. **Combinations.** The product of the best values per parameter, with the default kept in each
   list, single changes skipped (they were measured in step 1):

       python3 benchmarks/string-param-sweep.py combine --from <folder> [<folder> ...] --top 1
       python3 benchmarks/string-param-sweep.py combine --grid "string_flatten_limit=64K,128K;string_append_rope_min=8K,16K"

   `--top N` takes up to N values per parameter, and only values that beat the control. With all
   four parameters, `--top 1` is at most 11 cells and `--top 2` up to 72; prefer `--top 1`, or an
   explicit `--grid` over the two or three parameters that moved anything.

4. **Confirm.** Before changing a default in `AllocatorCommon.hpp`, re-run the winner against the
   control with `--repeat 3`, then run the full benchmark suite (`examples/benchmarks/run.mjs`) and
   the full gate: a default that changes which form a String takes is a runtime change.

## Cost

A cell is about 2 minutes for the 43-workload pass (the workloads' medians sum to about 8 s, times
14 iterations, plus process start-up) and about 25 s for `--set direct`. All four default ranges
in one sweep are 28 cells plus about 8 controls: about 75 minutes. Two parameters: about 40 minutes.
A `--top 1` combination over four parameters: about 30 minutes.
