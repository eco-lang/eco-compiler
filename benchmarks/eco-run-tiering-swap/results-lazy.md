# Lazy loop entries: measurement (step 11)

Plan: `plans/eco-run-tiering-11-lazy-loop-entries.md` (section Measurement, E10). Raw rows:
`runs-lazy.csv` (this directory); per-row logs were kept under `/tmp/ecorun/tier-build/step11/meas/`.

**Setup.** One binary for every row: `eco-run-tiertest` built from the finished tree (sha256
`44cc68aa819dd33f...`). `--no-cache --tier=on -O0`, count-loops (the default), `ECO_RUN_UNIT_LOG`
set in every row. The quiet gate (`quiet-gate.py`, busy CPUs over 5 s) ran before every row; its
reading is the `gate` column. One run per arm, rows strictly serial. A second run was taken only
under the plan's rule. W4 got one, because lazy-check's r1 whole-list cost was +1.3 %, inside the
1-3 % band.

Arms: `off` (switch unset), `lazy-check` (lazy sites, never wanted), `lazy`
(`ECO_RUN_TIER_TEST_SWAP=lazy`, N = 4096) and `eager` (`=on`, the 8.5 reference).

## Results

| workload | arm | gate | wall s | CPU s | peak RSS MiB | transfers | entries wanted / requested / lowered / armed | entry lowering s | armed − seen p50 / max |
|---|---|---|---|---|---|---|---|---|---|
| W7 OneLongCall | off | 0.03 | 8.54 | 8.72 | 95 | – | – | – | – |
| | lazy-check | 0.02 | 8.55 | 8.73 | 96 | 0 | 0 / 0 / 0 / 0 | 0 | – |
| | lazy | 0.02 | **5.12** | 5.31 | 96 | 1 | 1 / 1 / 1 / 1 | 0.005 | 5.6 ms / 5.6 ms |
| | eager | 0.01 | 5.13 | 5.30 | 96 | 1 | (1 unit armed) | – | – |
| W6a LongCalls | off | 0.02 | 5.53 | 5.67 | 93 | – | – | – | – |
| | lazy-check | 0.02 | 5.55 | 5.68 | 94 | 0 | 0 / 0 / 0 / 0 | 0 | – |
| | lazy | 0.02 | 5.12 | 5.28 | 95 | 1 | 1 / 1 / 1 / 1 | 0.007 | 7.3 ms / 7.3 ms |
| | eager | 0.01 | 5.11 | 5.26 | 94 | 1 | (1 unit armed) | – | – |
| W1 self-compile (r2) | off | 0.08 | 105.19 | 270.06 | 10336 | – | – | – | – |
| | lazy-check | 0.01 | 105.86 | 272.81 | 10325 | 0 | 0 / 0 / 0 / 0 | 0 | – |
| | lazy | 0.04 | 106.14 | 273.44 | 10409 | 8 | 2158 / 4 / 4 / 4 | 0.075 | 43 ms / 68 ms |
| | eager | 0.02 | 107.78 | 301.64 | 10462 | 136 | (916 units armed) | – | – |
| W3 Hello | off | 0.01 | 31.86 | 110.71 | 3478 | – | – | – | – |
| | lazy | 0.02 | 31.96 | 112.55 | 3416 | 0 | 30 / 0 / 0 / 0 | 0 | – |

W4 Bench jit-core, the whole-list geomean of the per-workload median ms:

| arm | r1 | r2 | mean | vs off | gates | entries requested = armed (r1, r2) | entry lowering s (r1, r2) |
|---|---|---|---|---|---|---|---|
| off | 87.551 | 89.535 | 88.543 | – | 0.02, 0.02 | – | – |
| lazy-check | 88.660 | 89.267 | 88.964 | +0.48 % | 0.02, 0.02 | 0 | 0 |
| lazy | 90.236 | 88.414 | 89.325 | +0.88 % | 0.02, 0.02 | 22, 25 | 0.215, 0.239 |
| eager | 94.332 | – | – | +6.5 % (vs the off mean) | 0.02 | (108 units armed) | – |

Per-workload medians from one pass, in ms (off / lazy-check / lazy / eager, r1). A single
workload's difference below about 5 % is not a result. array-map-captured 29/29/30/37,
list-fold 45/43/60/53 (r2: 56/62/42), kernel-callbacks 92/95/94/95, list-map 55/57/60/60,
json 71/70/78/75, dc-list-mapn 60/61/61/160. list-fold's spread between the two off runs
(45 and 56) is larger than any arm difference.

Code and tier work on W1 (r2):

| | off | lazy-check | lazy | eager |
|---|---|---|---|---|
| tier-0 text | 43.5 MB (r1) | 46.9 MB | 46.9 MB | 45.1 MB |
| tier-1 text | 3.55 MB | 3.55 MB | 3.55 MB + 7.7 KB of entries | 6.66 MB |
| unit tier lowering (sum of lowered − start) | 36.9 s | 36.7 s | 36.4 s | 63.1 s |
| units tiered | 2408 | 2408 | 2409 | 2418 |

Entry lowering, offline (E4, `eco-native-lower-check --lazy-entries`): Bench had 2,264 entries
(median 15.3 ms, against 29.5 ms for its unit's tier-1 object) and the compiler 12,713
(median 17.5 ms, against 34.1 ms). In both, every entry was lowered, and 0 of the entry digests
differed from the site digests.

The `armed − seen` latency runs from the monitor's round that saw the request to the release
store. The delay between the mutator's request and that round (at most one monitor period) is not
measured.

## Verdict (the rule fixed in the plan)

`gain(X) = OneLongCall(off) − OneLongCall(X)`; `cost(X) = X / off − 1`.

1. `gain(lazy)` = 8.54 − 5.12 = 3.42 s. `gain(eager)` = 8.54 − 5.13 = 3.41 s. The ratio is 1.00,
   at least the 0.8 required, and the lazy row took 1 transfer. **Holds.**
2. W1 wall: `cost(lazy)` = +0.90 % ≤ max(+0.64 %, 0) + 1 % = 1.64 %. **Holds.** W4 whole-list
   geomean, the mean of two runs: `cost(lazy)` = +0.88 % ≤ max(+0.48 %, 0) + 1 % = 1.48 %.
   **Holds.**

**Lazy entries are worth it.**

Flags:
- **Lazy costs less than eager: yes.** On W1, +0.90 % against +2.46 % wall (CPU +1.2 % against
  +11.7 %). On W4, +0.88 % against +6.5 %.
- **The countdown wastes: no.** On the W1 lazy row, 4 entries were lowered and about 1 was used
  (waste 3, more than half), but the entries' lowering took 0.075 s of 273 s of CPU (0.03 %), well
  under the rule's 1 %. No extra rows were run; N stays 4096.

W3 (Hello) and W6a are reported beside the verdict: W3 +0.3 % wall with no request, W6a lazy 5.12 s
against off 5.53 s.

## Notes

- **W1's output check.** The kept `compiler.mlir` is no longer the output of compiling today's
  sources, so every arm of W1 r1 failed detect-run's check against it, `off` included. Those rows
  are kept in the CSV, marked and not used. W1 was rerun (r2) with the reference set to the `off`
  row's output: all four arms produced byte-identical output.
- **Waste estimate.** The waste is measured per unit. The transfers word belongs to the unit, so
  "entries used" is Σ over units of min(armed entries, transfers). That is an estimate, made from
  the `tier-transfers` rows.
