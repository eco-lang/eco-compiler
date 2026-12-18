## 03-wrappers-applied-cold: summary (eval)

Raw folder: `/tmp/ecorun/predloop/03-wrappers-applied-cold`

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 03-wrappers-applied-cold | o0-1 | 148.32 | 10494592 | 15292 | 12089 | 3203 | 38.2 | 11.0 | 19.6 | 16.51 | 0.0009 | 6df292a9630215d1 |
| 03-wrappers-applied-cold | o2-1 | 143.67 | 10440484 | 14907 | 8219 | 6688 | 161.6 | 64.4 | 66.3 | 16.96 | 0.0010 | 6df292a9630215d1 |
| 03-wrappers-applied-cold | o2-2 | 142.69 | 10454188 | 14884 | 8139 | 6745 | 161.4 | 64.6 | 66.5 | 16.45 | 0.0003 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 03-wrappers-applied-cold | 16.684 | 27.604 | 90.677 | 90.677 | 3718616 | 14633 | 6926 | 161.244 | 69.272 | 70.288 | 0.0003 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 03-wrappers-applied-cold | 16.929 | 27.974 | 69.890 | 69.890 | 3504464 | 11169 | 6358 | 131.758 | 71.602 | 52.490 | 0.0004 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

