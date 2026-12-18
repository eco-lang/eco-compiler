# 07-best-score-rank: 05b + within each kind class, offers of one anchor and depth ordered by a fixed logistic score of P(called)

Date 2026-12-18; eco-run sha256 `75eff23739a28763` (kept: `/home/dev/ecorun-keep/predloop-bin/07-best-score-rank/eco-run`).
Folder: `step.patch` (whole change against `ref`, base 05b), `NOTES.md` (rule, weights, fit, tuning rows), `results.md`,
`summary.md`, `summary-dev.md`, `summary-eval.md`, `raw/` (plus `raw/fit/`: fit scripts, datasets' outputs, models, Hello
controls; `raw/{closure-targets,wrapper-jobs,firstn}-e3.txt`; fail-first outputs; the smoke `run-eco-run-tests` log).
Raw: `/tmp/ecorun/predloop/07-best-score-rank/` (stage logs `/tmp/ecorun/predloop/07-best-score-rank-{dev,eval}.txt`).
Dev stage 03:47:04-03:54:44 (D2 gate waited for load < 1.5; D3 hello/run:opt at load 1.37). Eval stage 03:54:45-04:06:45:
E1 o2-1 load 1.48 -> 2.63, o2-2 1.35 -> 2.69, E2 1.38 -> 1.20, E3 make-bench 1.20, make-hello 1.49.

Rule (see `NOTES.md`): 05b unchanged (graphs, near limit 32, reach 3, quiet stop, anchor, depth, the classes generic
wrapper / other / sat wrapper), plus within a class the offers of one anchor and depth go by a fixed score in steps of
half a unit of log-odds, ties in unit-id order. Score = log-odds of a logistic model that the unit is called, from its
kind (generic / sat wrapper, CAF, lambda, helper, constructor, ordinary), closure-only, log2 ops, log2(1 + fan-in),
log2(1 + fan-out) in the unit log's graph; weights fitted on the development set only (baseline unit logs of Bench's 11
D2 runs + the three D3 programs: 21,078 offers replayed from 05b's graphs, 1,100 later called; Newton, L2 1e-4), kept
as `kSpeculationScore*` constants in `runtime/src/jit/EcoSpeculation.h`. No cutoff (not safe on the dev set: p < 1 %
loses 37/1,077 Bench and 1/23 Hello calls). No cost term (fitted, tried in tune1-5; +15-20 ms on Hello back to back).
Six dev tuning rows `07-best-score-rank-tune1..6`; frozen = tune6 (code and constants; comments and tests changed after).
No harness change. Smoke: Unit 53/53, Jit 94/94, run-eco-run-tests 129 cases 1 failed (`cache-exit-not-delayed`, see
anomalies). New/changed tests seen failing first (`raw/failfirst-{jitspec,bands,scoreorder}.txt`).

## Verdict: FAIL (D3: hello/run:opt exit 0.1923 s > limit 0.1917 s, by 0.6 ms)

(verbatim from summary.md)

- E1 wall: mean 141.69 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 103.3, 104.2 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.075 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:opt (exit 0.192 > 0.192 or first 0.182 > 0.189)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

The limit is baseline 0.18257 x 1.05 = 0.19170; the row's median 0.19228 (runs 0.189 0.197 0.192 0.187 0.196; first
output 0.182 <= 0.189 passes). The other five probes pass (bench/ep1:opt 2.424 <= 2.516). Tables: `summary.md`.

## Against the earlier methods (information; the verdict is against the baseline)

| measure | baseline | 04 | 05b | 06 | 07-best-score-rank |
|---|---|---|---|---|---|
| E1 wall mean s | 143.16 | 137.98 | 139.43 | 141.62 | 141.69 |
| E1 spec units / unused | 36.9 k / 27.6 k | 16.1 k / 7.6 k | 29.4 k / 20.9 k | 29.5 k / 20.8 k | 29.4 k / 20.9 k |
| E1 spec CPU-s / wasted | 215.3 / 116.5 | 174.9 / 70.5 | 197.9 / 101.3 | 199.8 / 102.3 | 201.9 / 103.8 |
| E1 used | 9,295 | 8,484 | 8,564 | 8,641 | 8,499 |
| E1 lazy pauses s | 64.3 | 60.1 | 62.0 | 62.8 | 62.6 |
| E2 -O0 wall s | 147.72 | 145.72 | 146.48 | 147.42 | 147.98 |
| E3 make-bench wall s / wasted | 89.0 / 118.3 | 85.7 / 74.6 | 88.7 / 107.1 | 89.1 / 105.8 | 89.7 / 107.9 |
| E3 make-hello wall s / wasted | 67.3 / 87.9 | 62.9 / 64.1 | 64.9 / 77.6 | 65.7 / 80.1 | 65.9 / 79.8 |
| D1 overall | 1.071 | 1.052 | 1.061 | 1.057 | 1.075 |
| D2 sum of 10: spec / unused / wasted / pauses | 3,742 / 3,218 / 14.74 / 7.16 | 1,421 / 1,049 / 13.60 / 6.79 | 2,350 / 1,831 / 14.05 / 6.80 | 2,358 / 1,850 / 14.25 / 6.83 | 2,172 / 1,663 / 14.08 / 7.01 |
| json-long spec / CPU-s / used | 478 / 3.79 / 51 | 279 / 3.82 / 37 | 344 / 3.70 / 52 | 368 / 3.76 / 53 | 339 / 3.87 / 49 |
| D3 hello/run:opt exit / first s (limit 0.192 / 0.189) | 0.183 / 0.172 | 0.195 / 0.183 | 0.190 / 0.180 | 0.186 / 0.176 | 0.192 / 0.182 |
| D3 bench/ep1:opt exit s (limit 2.516) | 2.396 | 2.363 | 2.364 | 2.406 | 2.424 |
| D3 probes failing | - | 1 | 0 | 0 | 1 |

Others (compact, E1 wall / wasted / D3): 01 135.18 / 77.75 / FAIL; 02 149.91 / 59.9 / FAIL; 03 143.18 / 64.5 / FAIL;
05 141.31 / 108.4 / PASS.

## Diagnostics (information only; E3 unit logs, run 0 of each job)

First-N speculative jobs after each first call that were later called (`raw/firstn-e3.txt`, `firstn.py`):

| job | row | first calls | spec jobs / later called | first 1 / 3 / 10 jobs after a first call: later called | first calls held / joined / on demand | pauses s |
|---|---|---|---|---|---|---|
| make-bench | base | 13,867 | 35,992 / 8,533 | 1,939 / 3,987 / 6,643 | 7,515 / 1,028 / 5,324 | 67.25 |
| make-bench | 05b | 13,867 | 28,704 / 7,919 | 1,753 / 3,996 / 6,525 | 6,780 / 1,148 / 5,939 | 66.70 |
| make-bench | 06 | 13,867 | 28,727 / 7,970 | 1,721 / 3,988 / 6,526 | 6,850 / 1,129 / 5,888 | 67.14 |
| make-bench | 07 | 13,867 | 28,761 / 7,935 | 1,754 / 4,046 / 6,639 | 6,827 / 1,123 / 5,917 | 67.78 |
| make-hello | base | 9,036 | 26,191 / 5,367 | 1,221 / 2,501 / 4,111 | 4,703 / 667 / 3,666 | 49.43 |
| make-hello | 05b | 9,036 | 21,072 / 5,150 | 1,094 / 2,498 / 4,188 | 4,431 / 720 / 3,885 | 46.85 |
| make-hello | 06 | 9,036 | 21,173 / 5,221 | 1,073 / 2,419 / 4,221 | 4,553 / 669 / 3,814 | 47.53 |
| make-hello | 07 | 9,036 | 21,088 / 5,127 | 1,054 / 2,468 / 4,198 | 4,475 / 654 / 3,907 | 47.47 |

Closure targets (`raw/closure-targets-e3.txt`, 05b's `closure-targets.py`; 16,639 closure-target units):

| job | row | first-called | by speculation (pauses s) | on demand (pauses s) | speculated never called |
|---|---|---|---|---|---|
| make-bench | base | 5,072 | 2,911 (3.91) | 2,161 (20.60) | 3,636 |
| make-bench | 05b | 5,072 | 3,252 (4.21) | 1,820 (18.37) | 3,623 |
| make-bench | 06 | 5,072 | 3,273 (4.56) | 1,799 (18.39) | 3,609 |
| make-bench | 07 | 5,072 | 3,360 (4.88) | 1,712 (17.79) | 3,620 |
| make-hello | base | 3,057 | 1,651 (2.54) | 1,406 (13.31) | 2,987 |
| make-hello | 05b | 3,057 | 1,880 (2.33) | 1,177 (12.21) | 3,045 |
| make-hello | 06 | 3,057 | 1,919 (2.34) | 1,138 (11.99) | 3,047 |
| make-hello | 07 | 3,057 | 1,964 (2.27) | 1,093 (11.87) | 3,118 |

Wrapper jobs (`raw/wrapper-jobs-e3.txt`, 05b's `wrapjobs.py`):

| job | row | class | spec held (CPU s) | never called (CPU s) | first calls on demand (pauses s) |
|---|---|---|---|---|---|
| make-bench | 04 | wrapper-only | 0 (0.0) | 0 (0.0) | 3,127 (7.42) |
| make-bench | 04 | other | 15,771 (173.4) | 7,817 (74.4) | 2,786 (36.16) |
| make-bench | 05b | wrapper-only | 13,752 (32.3) | 12,976 (30.6) | 2,351 (5.38) |
| make-bench | 05b | other | 14,949 (165.1) | 7,797 (76.0) | 3,588 (47.44) |
| make-bench | 07 | wrapper-only | 13,764 (32.4) | 12,982 (30.7) | 2,345 (5.62) |
| make-bench | 07 | other | 14,994 (167.1) | 7,826 (76.6) | 3,572 (47.28) |
| make-hello | 04 | wrapper-only | 0 (0.0) | 0 (0.0) | 1,806 (4.32) |
| make-hello | 04 | other | 12,410 (128.9) | 7,346 (63.9) | 2,166 (30.02) |
| make-hello | 05b | wrapper-only | 9,759 (21.8) | 9,227 (20.7) | 1,274 (2.96) |
| make-hello | 05b | other | 11,310 (117.5) | 6,691 (56.5) | 2,611 (34.14) |
| make-hello | 07 | wrapper-only | 9,759 (21.9) | 9,220 (20.8) | 1,267 (3.00) |
| make-hello | 07 | other | 11,326 (118.7) | 6,736 (58.5) | 2,640 (35.64) |

## Reading

- FAILS D3 on hello/run:opt exit by 0.6 ms (0.1923 vs 0.1917); every other check passes. The same binary's code ran
  equal to 05b back to back on Hello in dev tuning (tune6 0.183 / 0.185 vs 05b 0.185 / 0.185, `raw/fit/hello-controls.txt`),
  and 05b's own stage row was 0.190; so this is within run-to-run spread, but the rule is the rule. Even if it had passed
  it would not have ranked: E1 wasted 103.8 CPU-s vs 05b 101.3 (+2.5 %, tie band) and E1 wall 141.69 vs 139.43.
- The score changes the order, not the set, and on the compiler the queue mostly drains between first calls (as 06
  found): E1 spec units / unused are 05b's to 0.1 %, used 8,499 vs 8,564. E3 shows the ordering did put called units
  earlier in each window on make-bench (first 3 / 10 later called 4,046 / 6,639 vs 05b 3,996 / 6,525; closure targets
  by speculation 3,360 vs 3,252, on-demand pauses 17.79 vs 18.37 s), but that did not lower total pauses (67.78 vs 66.70
  s) or wall (89.7 vs 88.7 s). On make-hello the first-1 hit count fell (1,054 vs 1,094) and pauses were flat.
- D2 (dev set): 7 % fewer speculative jobs (2,172 vs 2,350; more of the cheap tail is left at the quiet stop since the
  score favours larger units), the same waste (14.08 vs 14.05), pauses 7.01 vs 6.80 (05b's tune rows 6.72-6.80; tune6
  6.85). D1 1.075 (05b 1.061; D1 has no speculation, spread of earlier rows 1.032-1.071).
- The study's caveat holds a second time: within 05b's anchor/depth structure, re-ordering the offers of one first call
  moves little on the compiler, because the order matters only while that call's queue is still non-empty. The model's
  dev AUC (0.70-0.81 on Bench, < 0.5 on Hello) was better than 05b's id order (0.66-0.74 / 0.39), but the gain does not
  carry to wall or waste.

## Anomalies

- Smoke: `run-eco-run-tests` 128/129, `cache-exit-not-delayed` failed its timing margin (329.9 ms with a fresh cache vs
  307.1 ms without, limit +20 ms). That case runs `--speculate=off` (the method's code does not run), the same case failed
  in 03 for the same reason (325.7 vs 303.7), and load was 2.0 at the time. Not re-run (protocol: tests once).
- Pre-existing `build/runtime/src/codegen/core.647735` (dated Dec 17 07:40), not from this iteration; left in place.
- My wait loops used `pgrep -f spec-predict-eval.sh`, which matched their own command lines; they were stopped by hand
  after the stage ended (no effect on measurements: they only slept).
