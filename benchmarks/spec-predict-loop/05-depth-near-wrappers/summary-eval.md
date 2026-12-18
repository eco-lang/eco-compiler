## 05-depth-near-wrappers: summary (eval)

Raw folder: `/tmp/ecorun/predloop/05-depth-near-wrappers`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 05-depth-near-wrappers | o0-1 | 146.08 | 10525616 | 35000 | 12751 | 22249 | 55.5 | 28.4 | 17.2 | 16.52 | 0.0006 | 6df292a9630215d1 |
| 05-depth-near-wrappers | o2-1 | 142.09 | 10519644 | 32074 | 8591 | 23483 | 204.3 | 109.5 | 64.0 | 17.24 | 0.0017 | 6df292a9630215d1 |
| 05-depth-near-wrappers | o2-2 | 140.52 | 10469572 | 32045 | 8598 | 23447 | 202.4 | 107.3 | 63.6 | 16.77 | 0.0010 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 05-depth-near-wrappers | 17.154 | 26.299 | 90.043 | 90.043 | 3777088 | 31264 | 23290 | 202.893 | 112.804 | 69.074 | 0.0010 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 05-depth-near-wrappers | 16.998 | 26.289 | 66.980 | 66.980 | 3170400 | 23490 | 18400 | 147.074 | 85.227 | 49.496 | 0.0007 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

