## 04-wrappers-depth: summary (eval)

Raw folder: `/tmp/ecorun/predloop/04-wrappers-depth`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 04-wrappers-depth | o0-1 | 145.72 | 10392400 | 16955 | 12774 | 4181 | 42.5 | 13.0 | 15.4 | 17.07 | 0.0011 | 6df292a9630215d1 |
| 04-wrappers-depth | o2-1 | 138.63 | 10452556 | 16070 | 8474 | 7596 | 175.9 | 71.1 | 60.5 | 16.95 | 0.0019 | 6df292a9630215d1 |
| 04-wrappers-depth | o2-2 | 137.33 | 10502652 | 16117 | 8494 | 7623 | 173.9 | 69.9 | 59.6 | 17.29 | 0.0009 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 04-wrappers-depth | 17.585 | 26.665 | 85.733 | 85.733 | 3720828 | 15771 | 7817 | 173.945 | 74.577 | 64.415 | 0.0006 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 04-wrappers-depth | 17.245 | 26.154 | 62.935 | 62.935 | 3127508 | 12410 | 7346 | 129.372 | 64.124 | 45.199 | 0.0043 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

