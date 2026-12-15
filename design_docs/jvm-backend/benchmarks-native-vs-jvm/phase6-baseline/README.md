# Phase-6 baseline (phase-5 final tools), 2026-12-14

The K8 protocol of `plans/jvm-phase6-05-gates-and-close-out.md`, run with the **final phase-5 tools**
on every row phase 6 claims (42 rows), before any phase-6 change. Each row ran natively and on the
JVM in **3 separate processes**, interleaved (native, JVM steady; three times); the table gives the
minimum and the median of the 3 process medians. Native: warm-up 3 / runs 11; JVM steady: warm-up 20
/ runs 15 (the phase-5 final-tree settings, `--jvm-steady 20:15`); JVM at the default warm-up not run
(`--steady-only`). Sizes: the native sizes. JVM flags: `--enable-native-access=ALL-UNNAMED` only
(G1, default heap), Temurin 27.0.1.1+4.

## Tools (md5)

| tool | md5 |
|---|---|
| `eco-jvmc` (from `build/runtime/src/codegen/jvm/`) | `00347f9bf2ce76509420b65e19add484` |
| `eco-runtime.jar` (from `build/jvm/`) | `2b1449bfe2f552278468b3daf6f8eedf` |
| Stage 1 `guida.js` (from `build/compiler/build-xhr/bin/`) | `cf41e65e783b83bd0aaf239f15bd8c04` |
| native program `build/bench` (the final-tree one, built by native `eco` `f00e487c…`) | `c4300dc6409d94e0a4f3a88a8cb5dfc9` |
| `build/bench.jar` (built here from today's `src/`) | `4c8ab1bb034d86a0399bda08ce6a2d4e` |

The tools are kept in `/tmp/jvm6/W0/baseline-tools/` (`bin/`, `share/eco/{system,experimental}`
snapshots of `system-kernel-cpp` and `experimental-kernel-cpp` taken 2026-12-14 12:15, `eco-home/`
from the phase-5 compare-fix run, `native-prog/bench`). `bench.jar` differs from the final tree's
`c2421cb1…` because the runtime jar is the later compare-fix one and the ListSpans descriptions
changed (strings only).

## Commands

```bash
/tmp/jvm6/W0/run-rows.sh /tmp/jvm6/W0/baseline-tools /tmp/jvm6/W0/baseline-run2
# = build bench.jar with the tools (eco make src/Bench.elm --output=build/bench.jar, private ECO_HOME),
#   then under flock /tmp/jvm2/heavy.lock, once the 1-min load is below 2:
#   JAVA=/work/build/toolchain/jdk/bin/java node run.mjs --no-build --skip-elm --skip-js --warmup 3 \
#     --runs 11 --jvm-steady 20:15 --steady-only --processes 3 --timeout 600 <the 42 rows>
python3 table.py results.json            # this table; table.py before.json after.json compares two runs
```

`run-rows.sh` and `table.py` here are copies of `/tmp/jvm6/W0/run-rows.sh` and `/tmp/jvm6/W0/table.py`.
Run 13:37-13:56 UTC, 1-minute load 1.1 at start, at most 1.78 during the run (`load.log`, every 10 s;
each row's `loadAtStart`/`loadAtEnd` in `results.json`). No check failed, no JVM process failed.

**Run 1 discarded** (`run1-under-load/`): the same command at 12:30-13:01 started at load 1.9, but an
unlocked E2E tier of another agent ran for most of it (load 13-15). Its natives were up to 2.3x slower
and its JVM steady times up to 3x slower (bytes-frame-prefixed's process medians 2,796 / 4,422 / 6,429
ms). Kept only as a warning: the heavy lock does not keep unlocked E2E tiers off the machine, so
check `load.log` before trusting a run.

## Results (ms; min and median of 3 process medians)

| row | size | native min | native med | jvm min | jvm med | jvm/native (med) | jvm process medians |
|---|---:|---:|---:|---:|---:|---:|---|
| bytes-frame | 15000 | 105.0 | 107.0 | 1670.0 | 1698.0 | 15.87x | 1670.0 / 1698.0 / 1717.0 |
| bytes-frame-prefixed | 15000 | 137.0 | 138.0 | 1740.0 | 1743.0 | 12.63x | 1740.0 / 1753.0 / 1743.0 |
| string-search-contains-flat | 620 | 76.0 | 76.0 | 180.0 | 185.0 | 2.43x | 180.0 / 185.0 / 191.0 |
| string-search-contains-utf8 | 1100 | 72.0 | 76.0 | 290.0 | 310.0 | 4.08x | 310.0 / 311.0 / 290.0 |
| string-search-contains-rope | 970 | 124.0 | 125.0 | 266.0 | 270.0 | 2.16x | 271.0 / 270.0 / 266.0 |
| string-search-indexes-flat | 600 | 100.0 | 100.0 | 170.0 | 184.0 | 1.84x | 170.0 / 184.0 / 190.0 |
| string-search-indexes-utf8 | 1100 | 108.0 | 108.0 | 274.0 | 285.0 | 2.64x | 274.0 / 286.0 / 285.0 |
| string-search-indexes-rope | 600 | 58.0 | 59.0 | 149.0 | 150.0 | 2.54x | 150.0 / 156.0 / 149.0 |
| string-search-split-flat | 1400 | 68.0 | 68.0 | 125.0 | 127.0 | 1.87x | 136.0 / 127.0 / 125.0 |
| string-search-split-utf8 | 4600 | 131.0 | 133.0 | 323.0 | 326.0 | 2.45x | 326.0 / 330.0 / 323.0 |
| string-search-split-rope | 2900 | 81.0 | 81.0 | 204.0 | 205.0 | 2.53x | 206.0 / 204.0 / 205.0 |
| string-search-affix-flat | 55000 | 122.0 | 122.0 | 120.0 | 121.0 | 0.99x | 120.0 / 121.0 / 122.0 |
| string-search-affix-utf8 | 130000 | 104.0 | 104.0 | 181.0 | 182.0 | 1.75x | 181.0 / 182.0 / 187.0 |
| string-search-affix-rope | 38000 | 147.0 | 147.0 | 53.0 | 54.0 | 0.37x | 55.0 / 54.0 / 53.0 |
| string-search-rope-tiny-leaves | 150 | 50.0 | 51.0 | 199.0 | 205.0 | 4.02x | 199.0 / 205.0 / 206.0 |
| string-html-scan | 62 | 84.0 | 86.0 | 95.0 | 108.0 | 1.26x | 108.0 / 95.0 / 113.0 |
| list-take-drop | 1500 | 11.0 | 12.0 | 101.0 | 101.0 | 8.42x | 102.0 / 101.0 / 101.0 |
| list-append | 500 | 17.0 | 17.0 | 92.0 | 94.0 | 5.53x | 94.0 / 92.0 / 94.0 |
| list-length | 1400 | 0.00 | 0.00 | 91.0 | 91.0 | - | 91.0 / 91.0 / 91.0 |
| list-reverse | 900 | 25.0 | 25.0 | 72.0 | 72.0 | 2.88x | 72.0 / 72.0 / 76.0 |
| list-foldr | 800 | 63.0 | 63.0 | 105.0 | 105.0 | 1.67x | 105.0 / 106.0 / 105.0 |
| list-indexed-map | 250 | 21.0 | 21.0 | 36.0 | 36.0 | 1.71x | 36.0 / 36.0 / 37.0 |
| list-map-cons | 500 | 40.0 | 40.0 | 73.0 | 78.0 | 1.95x | 82.0 / 78.0 / 73.0 |
| list-filter-map | 500 | 39.0 | 40.0 | 35.0 | 37.0 | 0.93x | 35.0 / 37.0 / 44.0 |
| list-map | 2600000 | 56.0 | 57.0 | 29.0 | 29.0 | 0.51x | 29.0 / 29.0 / 30.0 |
| list-walk-map | 160000 | 72.0 | 73.0 | 138.0 | 144.0 | 1.97x | 146.0 / 144.0 / 138.0 |
| list-walk-take | 160000 | 92.0 | 93.0 | 135.0 | 135.0 | 1.45x | 143.0 / 135.0 / 135.0 |
| cb-list-accessor | 900 | 82.0 | 83.0 | 133.0 | 134.0 | 1.61x | 134.0 / 135.0 / 133.0 |
| cb-list-map2-kernel | 700 | 68.0 | 69.0 | 102.0 | 102.0 | 1.48x | 102.0 / 111.0 / 102.0 |
| cb-list-any-kernel | 1400 | 21.0 | 21.0 | 53.0 | 64.0 | 3.05x | 64.0 / 68.0 / 53.0 |
| dc-list-mapn | 1000000 | 60.0 | 61.0 | 43.0 | 47.0 | 0.77x | 50.0 / 47.0 / 43.0 |
| hot-lambda | 4100000 | 120.0 | 123.0 | 151.0 | 154.0 | 1.25x | 154.0 / 151.0 / 154.0 |
| list-short | 160 | 50.0 | 51.0 | 46.0 | 46.0 | 0.90x | 46.0 / 46.0 / 48.0 |
| nqueens | 12 | 394.0 | 395.0 | 175.0 | 178.0 | 0.45x | 178.0 / 175.0 / 178.0 |
| sudoku | 340 | 115.0 | 116.0 | 149.0 | 150.0 | 1.29x | 152.0 / 149.0 / 150.0 |
| sort | 940000 | 120.0 | 121.0 | 142.0 | 143.0 | 1.18x | 158.0 / 143.0 / 142.0 |
| base64 | 770000 | 124.0 | 128.0 | 110.0 | 113.0 | 0.88x | 116.0 / 110.0 / 113.0 |
| utf8-bytes | 1300000 | 83.0 | 84.0 | 67.0 | 68.0 | 0.81x | 69.0 / 67.0 / 68.0 |
| adler32 | 1800000 | 122.0 | 124.0 | 51.0 | 51.0 | 0.41x | 51.0 / 51.0 / 52.0 |
| bytes-dynamic | 840000 | 87.0 | 92.0 | 58.0 | 58.0 | 0.63x | 64.0 / 58.0 / 58.0 |
| bytes-static | 1100000 | 60.0 | 63.0 | 51.0 | 72.0 | 1.14x | 51.0 / 79.0 / 72.0 |

Against the phase-5 final-tree single-process figures (`../final-tree/results-native-sizes.json`),
the native medians agree within 3% on every row. JVM steady medians moved by more than 6% on:
list-take-drop 129 -> 101 (the R3 episodic effect: all three processes here landed low), list-map
40 -> 29, list-filter-map 44 -> 37, sort 164 -> 143, bytes-dynamic 64 -> 58, string-search-rope-tiny-leaves
222 -> 205, list-indexed-map 39 -> 36, and up: cb-list-any-kernel 45 -> 64, dc-list-mapn 42 -> 47,
string-search-indexes-flat 169 -> 184, list-map-cons 73 -> 78. Rows whose three JVM process medians
spread by more than 10% (max/min): bytes-static 1.55, cb-list-any-kernel 1.28, list-filter-map 1.26,
string-html-scan 1.19, dc-list-mapn 1.16, string-search-indexes-flat 1.12, list-map-cons 1.12, sort
1.11. On those, a before/after claim should quote the minimum as well as the median, or use more
processes (`PROCESSES=5`).
