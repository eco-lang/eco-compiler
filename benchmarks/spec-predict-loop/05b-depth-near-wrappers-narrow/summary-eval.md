## 05b-depth-near-wrappers-narrow: summary (eval)

Raw folder: `/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 05b-depth-near-wrappers-narrow | o0-1 | 146.48 | 10472720 | 32762 | 13062 | 19700 | 54.4 | 26.4 | 16.7 | 16.41 | 0.0007 | 6df292a9630215d1 |
| 05b-depth-near-wrappers-narrow | o2-1 | 139.55 | 10479452 | 29418 | 8538 | 20880 | 198.4 | 101.8 | 62.1 | 16.44 | 0.0035 | 6df292a9630215d1 |
| 05b-depth-near-wrappers-narrow | o2-2 | 139.31 | 10408328 | 29452 | 8589 | 20863 | 197.4 | 100.7 | 61.9 | 16.69 | 0.0014 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 05b-depth-near-wrappers-narrow | 17.260 | 26.137 | 88.683 | 88.683 | 3717444 | 28701 | 20773 | 198.112 | 107.137 | 67.479 | 0.0009 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 05b-depth-near-wrappers-narrow | 17.028 | 25.948 | 64.861 | 64.861 | 3145216 | 21069 | 15918 | 139.746 | 77.566 | 47.336 | 0.0038 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

