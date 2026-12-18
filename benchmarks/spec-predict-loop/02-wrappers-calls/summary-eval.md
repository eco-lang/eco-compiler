## 02-wrappers-calls: summary (eval)

Raw folder: `/tmp/ecorun/predloop/02-wrappers-calls`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 02-wrappers-calls | o0-1 | 150.85 | 10376056 | 14215 | 11866 | 2349 | 36.3 | 9.5 | 21.9 | 16.98 | 0.0100 | 6df292a9630215d1 |
| 02-wrappers-calls | o2-1 | 150.48 | 10544892 | 13889 | 7968 | 5921 | 156.4 | 60.1 | 72.4 | 17.26 | 0.0053 | 6df292a9630215d1 |
| 02-wrappers-calls | o2-2 | 149.33 | 10427740 | 13939 | 8048 | 5891 | 156.2 | 59.7 | 71.9 | 16.99 | 0.0046 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 02-wrappers-calls | 17.091 | 28.830 | 95.784 | 95.784 | 3711884 | 13373 | 5976 | 154.009 | 63.934 | 74.964 | 0.0043 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 02-wrappers-calls | 17.144 | 28.823 | 72.841 | 72.841 | 3495800 | 10030 | 5424 | 125.483 | 67.931 | 55.212 | 0.0106 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

