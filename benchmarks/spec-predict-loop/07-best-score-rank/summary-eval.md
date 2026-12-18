## 07-best-score-rank: summary (eval)

Raw folder: `/tmp/ecorun/predloop/07-best-score-rank`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 07-best-score-rank | o0-1 | 147.98 | 10566396 | 32622 | 12853 | 19769 | 55.0 | 26.8 | 16.7 | 17.05 | 0.0013 | 6df292a9630215d1 |
| 07-best-score-rank | o2-1 | 142.70 | 10404032 | 29345 | 8469 | 20876 | 201.3 | 103.3 | 62.7 | 17.72 | 0.0032 | 6df292a9630215d1 |
| 07-best-score-rank | o2-2 | 140.69 | 10405420 | 29424 | 8528 | 20896 | 202.6 | 104.2 | 62.6 | 17.10 | 0.0034 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 07-best-score-rank | 17.347 | 26.450 | 89.746 | 89.746 | 3773232 | 28758 | 20808 | 200.364 | 107.896 | 68.546 | 0.0026 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 07-best-score-rank | 17.377 | 26.374 | 65.850 | 65.850 | 3192544 | 21085 | 15956 | 141.408 | 79.756 | 47.956 | 0.0028 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

