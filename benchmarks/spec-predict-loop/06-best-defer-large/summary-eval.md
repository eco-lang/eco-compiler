## 06-best-defer-large: summary (eval)

Raw folder: `/tmp/ecorun/predloop/06-best-defer-large`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 06-best-defer-large | o0-1 | 147.42 | 10569408 | 33054 | 13304 | 19750 | 55.0 | 26.5 | 16.5 | 17.24 | 0.0019 | 6df292a9630215d1 |
| 06-best-defer-large | o2-1 | 141.97 | 10537104 | 29478 | 8644 | 20834 | 199.2 | 102.0 | 62.5 | 17.41 | 0.0003 | 6df292a9630215d1 |
| 06-best-defer-large | o2-2 | 141.26 | 10427460 | 29459 | 8637 | 20822 | 200.3 | 102.5 | 63.0 | 17.01 | 0.0030 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 06-best-defer-large | 17.303 | 26.348 | 89.052 | 89.052 | 3767456 | 28724 | 20745 | 197.143 | 105.817 | 67.903 | 0.0003 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 06-best-defer-large | 17.182 | 26.143 | 65.676 | 65.676 | 3148092 | 21170 | 15948 | 141.588 | 80.132 | 48.008 | 0.0052 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

