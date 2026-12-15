# Phase-6 final results (2026-12-15)

The K8 protocol of `plans/jvm-phase6-05-gates-and-close-out.md` on the final phase-6 tree; written up in
`../../benchmarks-native-vs-jvm.md`, section "Phase 6". Machine as in that document's method section; JDK
Temurin 27.0.1.1+4, G1 default heap, `--enable-native-access=ALL-UNNAMED` only.

## Tools (md5)

| tool | md5 |
|---|---|
| `eco-jvmc` | `6f6af57099192fedd8bf88bcd8189f0b` |
| `eco-runtime.jar` | `483e3e29a7e9d26bbceb3b292d22aa6a` |
| Stage 1 `guida.js` (embedded profile with `bytesFusion.enabled`) | `18bf29bce4d5a8f9d0ca9ee7439bbf41` |
| native program `build/bench` (phase 5's, native unchanged) | `c4300dc6409d94e0a4f3a88a8cb5dfc9` |
| `build/bench.jar` (today's `src/`, prints `samplesMs`) | `87c0ea0577b614aa47b9bc231fdc20cf` |

## Files

| file | what |
|---|---|
| `results.json`, `run-full.log`, `load-full.log`, `foreign-full.log` | the whole suite, one process per workload and mode: native 3/11, JVM default 3/11, JVM steady 20:15 (`run-rows2.sh <tools> <out> ALL` with `PROCESSES=1 STEADY_ONLY=0`) |
| `results-rows-n3.json`, `run-rows-n3.log`, `foreign-rows-n3.log` | the 42 rows phase 6 claims, N = 3, steady only (as `../phase6-baseline/`) |
| `results-rows-n5.json`, `run-rows-n5.log` | the bimodal rows and list-short / cb-list-accessor, N = 5 |
| `ab-steady.json`, `ab-default.json`, `ab-bisect-*.log` | A/B: phase-5 `bench.jar` (`4c8ab1bb…`) against this one, alternating, 3 processes each, steady 20:15 and default 3/11 (`ab.py`) |
| `bisect-steady.json`, `bisect-default.json` | one process per stage jar: p5 = phase 5 (`4c8ab1bb`), p01 = plan 01 fused (`b9d484c8`), p02 = plan 02 (`cc592307`), p03 = plan 03 step B (`a8e1c873`), s1 = plan 04 S1 eco-jvmc only (`2476f317`), s3 = S1-S3 installed (`f010fb77`), s4 = S4 (`51217c79`), s5 = S5 (`e05d1021`, built with the pre-flip guida.js), final (`87c0ea05`) |
| `viewcount-regressions.txt` | `-Deco.lists.viewCount=true -Deco.lists.viewStacks=100` on sexpr, levenshtein, fannkuch-redux, word-freq |
| `tables.md`, `mk6.py` | every table, including all 229 workloads; `mk6.py results-rows-n5.json` regenerates it from the scratch layout |
| `run-rows2.sh` | `/tmp/jvm6/W0/run-rows.sh` plus `ALL`, `STEADY_ONLY=0` and a foreign-load sampler |

Each timed run held `flock /tmp/jvm2/heavy.lock`, started at 1-minute load below 1.5, and its foreign load
(CPU outside the run's process tree, sampled every 10 s) stayed at or below 0.15 (suite), 0.43 (N = 3) and
0.15 (N = 5) cores. The suite's 1-minute load touched 2.08 once (the run's own JVM threads).
