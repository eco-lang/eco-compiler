# eco-run tiering prototype (step 01): results

Written by `proto-run.py summary` from the rows under `/tmp/ecorun/tier-build/step01`. Every `list` row is
**optimistic**: it tiers step 00's hot units at the times step 00's model found them hot
(perfect foresight, no detection lag, no sampler, no wrong guesses).

## Every compiler row

| row | arm | mode | probe | CPUs | level | wall s | user+sys s | peak RSS GiB | load at start | threads/spec | main at s | pauses | pause s | pause p99 / max ms | tier units published / queued | abandoned (abi) | packed / fresh | tier lowering CPU s | tier facts ms | exit wait ms | pauses behind a tier link (ms) | check |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0-dev-long | off-O0 | dev | long | all | -O0 | 181.16 | 299.14 | 9.91 | 1.45 | 8/3 | 16.02 | 23467 | 19.02 | 5.901 / 149.8 | - | - | - | - | - | 0.7 | - | ok 78a2e6c2 |
| off-O2-dev-long | off-O2 | dev | long | all | -O2 | 170.89 | 405.13 | 9.97 | 1.24 | 8/3 | 16.72 | 16617 | 68.33 | 36.905 / 1032.6 | - | - | - | - | - | 2.2 | - | ok 78a2e6c2 |
| off-O0-opt-long | off-O0 | opt | long | all | -O0 | 148.84 | 268.32 | 10.06 | 1.37 | 8/3 | 17.75 | 18011 | 15.69 | 6.884 / 219.7 | - | - | - | - | - | 0.4 | - | ok 78a2e6c2 |
| off-O2-opt-long | off-O2 | opt | long | all | -O2 | 142.92 | 389.16 | 10.21 | 1.49 | 8/3 | 17.90 | 14485 | 61.71 | 37.676 / 998.3 | - | - | - | - | - | 0.9 | - | ok 78a2e6c2 |
| P2k2-dev-long | P2k2 | dev | long | all | -O0 | 139.85 | 274.61 | 9.96 | 1.46 | 8/3 | 16.46 | 23466 | 19.35 | 6.006 / 149.8 | 863 / 863 | 0 (0) | 0 / 863 | 17.168 | 256.4 | 1.8 | 56 (9.327) | ok 78a2e6c2 |
| P3-dev-long | P3 | dev | long | all | -O0 | 139.12 | 272.66 | 9.95 | 1.31 | 8/3 | 16.15 | 23467 | 18.94 | 5.705 / 163.0 | 861 / 861 | 0 (0) | 0 / 861 | 17.217 | 270.8 | 0.7 | 41 (5.792) | ok 78a2e6c2 |
| P2k4-dev-long | P2k4 | dev | long | all | -O0 | 138.82 | 274.61 | 10.06 | 1.47 | 8/3 | 16.49 | 23466 | 19.16 | 5.764 / 220.7 | 861 / 861 | 0 (0) | 0 / 861 | 17.366 | 265.1 | 0.8 | 57 (8.472) | ok 78a2e6c2 |
| P4-dev-long | P4 | dev | long | all | -O0 | 138.71 | 272.38 | 9.93 | 1.3 | 8/3 | 16.22 | 23467 | 19.40 | 5.909 / 148.9 | 861 / 861 | 0 (0) | 0 / 861 | 17.076 | 256.2 | 2.0 | 64 (10.298) | ok 78a2e6c2 |
| P4-dev-long-r2 | P4 | dev | long | all | -O0 | 139.29 | 273.20 | 9.85 | 1.27 | 8/3 | 16.18 | 23466 | 19.20 | 5.905 / 148.8 | 862 / 862 | 0 (0) | 0 / 862 | 17.135 | 255.7 | 0.1 | 42 (6.331) | ok 78a2e6c2 |
| P2k4-dev-long-r2 | P2k4 | dev | long | all | -O0 | 138.49 | 275.46 | 10.00 | 1.42 | 8/3 | 16.16 | 23467 | 19.07 | 5.789 / 152.1 | 861 / 861 | 0 (0) | 0 / 861 | 17.123 | 256.5 | 3.5 | 62 (8.366) | ok 78a2e6c2 |
| P3-dev-long-r2 | P3 | dev | long | all | -O0 | 139.61 | 274.41 | 9.92 | 1.27 | 8/3 | 16.45 | 23466 | 19.36 | 5.953 / 160.1 | 863 / 863 | 0 (0) | 0 / 863 | 17.261 | 268.2 | 0.1 | 28 (4.560) | ok 78a2e6c2 |
| P2k2-dev-long-r2 | P2k2 | dev | long | all | -O0 | 139.61 | 273.79 | 9.94 | 1.42 | 8/3 | 16.47 | 23466 | 19.32 | 5.969 / 155.0 | 863 / 863 | 0 (0) | 0 / 863 | 17.123 | 266.5 | 0.7 | 45 (5.671) | ok 78a2e6c2 |
| P2k2-opt-long | P2k2 | opt | long | all | -O0 | 111.70 | 250.47 | 10.02 | 1.48 | 8/3 | 17.95 | 18006 | 16.06 | 6.889 / 214.4 | 781 / 781 | 0 (0) | 0 / 781 | 15.583 | 362.1 | 0.9 | 30 (5.276) | ok 78a2e6c2 |
| P3-opt-long | P3 | opt | long | all | -O0 | 111.34 | 250.40 | 10.16 | 1.29 | 8/3 | 17.93 | 18006 | 16.12 | 7.033 / 220.4 | 781 / 781 | 0 (0) | 0 / 781 | 15.398 | 332.4 | 0.6 | 29 (4.277) | ok 78a2e6c2 |
| P2k4-opt-long | P2k4 | opt | long | all | -O0 | 111.36 | 250.75 | 10.00 | 1.43 | 8/3 | 17.75 | 18006 | 16.29 | 7.106 / 203.9 | 781 / 781 | 0 (0) | 0 / 781 | 15.367 | 361.0 | 0.7 | 33 (4.723) | ok 78a2e6c2 |
| P4-opt-long | P4 | opt | long | all | -O0 | 111.25 | 248.72 | 10.14 | 1.35 | 8/3 | 17.70 | 18006 | 16.23 | 7.153 / 214.9 | 781 / 781 | 0 (0) | 0 / 781 | 15.293 | 308.4 | 0.7 | 37 (5.994) | ok 78a2e6c2 |
| P4-opt-long-r2 | P4 | opt | long | all | -O0 | 111.07 | 249.26 | 10.07 | 1.46 | 8/3 | 17.50 | 18006 | 16.34 | 6.989 / 214.2 | 781 / 781 | 0 (0) | 0 / 781 | 15.340 | 363.9 | 0.1 | 45 (6.164) | ok 78a2e6c2 |
| P2k4-opt-long-r2 | P2k4 | opt | long | all | -O0 | 111.06 | 250.34 | 10.03 | 1.28 | 8/3 | 17.65 | 18006 | 15.93 | 7.231 / 214.5 | 781 / 781 | 0 (0) | 0 / 781 | 15.151 | 347.3 | 0.5 | 33 (5.405) | ok 78a2e6c2 |
| P3-opt-long-r2 | P3 | opt | long | all | -O0 | 111.19 | 249.84 | 10.18 | 1.39 | 8/3 | 17.68 | 18006 | 16.18 | 7.026 / 207.4 | 781 / 781 | 0 (0) | 0 / 781 | 15.321 | 318.3 | 0.6 | 33 (4.050) | ok 78a2e6c2 |
| P2k2-opt-long-r2 | P2k2 | opt | long | all | -O0 | 111.05 | 250.17 | 10.14 | 1.39 | 8/3 | 17.67 | 18006 | 16.25 | 7.126 / 197.9 | 781 / 781 | 0 (0) | 0 / 781 | 15.303 | 369.8 | 0.8 | 45 (8.648) | ok 78a2e6c2 |
| P6-dev-long | P6 | dev | long | all | -O0 | 138.92 | 276.32 | 9.92 | 1.3 | 8/3 | 16.48 | 23466 | 19.18 | 5.612 / 149.8 | 861 / 861 | 0 (0) | 246 / 615 | 17.152 | 246.7 | 2.1 | 0 (0.000) | ok 78a2e6c2 |
| P5-dev-long | P5 | dev | long | all | -O0 | 138.99 | 272.19 | 10.03 | 1.3 | 8/3 | 16.05 | 23466 | 19.20 | 5.941 / 147.6 | 861 / 861 | 0 (0) | 0 / 861 | 17.219 | 263.5 | 3.6 | 37 (5.472) | ok 78a2e6c2 |
| P6-dev-long-r2 | P6 | dev | long | all | -O0 | 138.80 | 274.53 | 9.92 | 1.33 | 8/3 | 16.53 | 23467 | 19.08 | 5.897 / 148.3 | 861 / 861 | 0 (0) | 241 / 620 | 17.203 | 258.9 | 3.0 | 0 (0.000) | ok 78a2e6c2 |
| P6-opt-long | P6 | opt | long | all | -O0 | 111.44 | 250.56 | 9.97 | 1.34 | 8/3 | 17.78 | 18006 | 16.04 | 6.974 / 220.5 | 781 / 781 | 0 (0) | 257 / 524 | 15.392 | 288.5 | 0.6 | 0 (0.000) | ok 78a2e6c2 |
| P5-opt-long | P5 | opt | long | all | -O0 | 111.45 | 250.12 | 9.99 | 1.4 | 8/3 | 17.93 | 18006 | 16.23 | 7.056 / 173.9 | 781 / 781 | 0 (0) | 0 / 781 | 15.279 | 305.4 | 0.6 | 27 (4.647) | ok 78a2e6c2 |
| P6-opt-long-r2 | P6 | opt | long | all | -O0 | 111.04 | 249.76 | 10.10 | 1.27 | 8/3 | 17.72 | 18006 | 16.02 | 6.826 / 208.8 | 781 / 781 | 0 (0) | 267 / 514 | 15.315 | 319.5 | 0.7 | 0 (0.000) | ok 78a2e6c2 |
| Pb-dev-long | Pb | dev | long | all | -O0 | 136.06 | 268.78 | 9.86 | 1.29 | 8/3 | 16.27 | 23467 | 19.18 | 5.803 / 159.4 | 988 / 988 | 0 (0) | 0 / 988 | 16.414 | 0.0 | 0.6 | 31 (3.719) | ok 78a2e6c2 |
| P5selfc-dev-long | P5selfc | dev | long | all | -O0 | 138.97 | 273.95 | 9.86 | 1.45 | 8/3 | 16.19 | 23466 | 19.17 | 5.707 / 143.7 | 861 / 861 | 0 (0) | 0 / 861 | 17.207 | 260.9 | 0.9 | 0 (0.000) | ok 78a2e6c2 |
| Pb-opt-long | Pb | opt | long | all | -O0 | 109.89 | 244.78 | 10.11 | 1.31 | 8/3 | 17.93 | 18011 | 15.84 | 6.945 / 211.4 | 836 / 836 | 0 (0) | 0 / 836 | 14.621 | 0.0 | 0.7 | 13 (1.704) | ok 78a2e6c2 |
| P5selfc-opt-long | P5selfc | opt | long | all | -O0 | 111.57 | 248.95 | 10.14 | 1.48 | 8/3 | 18.07 | 18006 | 16.08 | 6.934 / 216.5 | 781 / 781 | 0 (0) | 0 / 781 | 15.313 | 313.7 | 0.7 | 0 (0.000) | ok 78a2e6c2 |
| off-O2-dev-long-r2 | off-O2 | dev | long | all | -O2 | 170.01 | 404.45 | 9.84 | 1.31 | 8/3 | 16.30 | 16617 | 69.86 | 37.691 / 986.7 | - | - | - | - | - | 1.8 | - | ok 78a2e6c2 |
| off-O0-dev-long-r2 | off-O0 | dev | long | all | -O0 | 178.93 | 293.97 | 9.99 | 1.47 | 8/3 | 16.09 | 23467 | 18.89 | 5.769 / 155.8 | - | - | - | - | - | 4.7 | - | ok 78a2e6c2 |
| off-O2-opt-long-r2 | off-O2 | opt | long | all | -O2 | 143.06 | 389.24 | 10.06 | 1.26 | 8/3 | 18.05 | 14485 | 61.45 | 38.078 / 1052.0 | - | - | - | - | - | 0.8 | - | ok 78a2e6c2 |
| off-O0-opt-long-r2 | off-O0 | opt | long | all | -O0 | 150.27 | 270.81 | 10.10 | 1.32 | 8/3 | 18.00 | 18011 | 15.82 | 6.909 / 204.2 | - | - | - | - | - | 0.6 | - | ok 78a2e6c2 |
| off-O0-dev-short | off-O0 | dev | short | all | -O0 | 31.02 | 100.34 | 2.94 | 1.43 | 8/3 | 16.34 | 15221 | 13.57 | 6.511 / 165.5 | - | - | - | - | - | 0.8 | - | ok d71ec214 |
| best-dev-short | best | dev | short | all | -O0 | 31.33 | 103.08 | 2.99 | 1.41 | 8/3 | 16.27 | 15221 | 13.93 | 6.851 / 166.8 | 36 / 36 | 0 (0) | 0 / 36 | 0.830 | 277.3 | 1.2 | 23 (2.620) | ok d71ec214 |
| best-dev-short-r2 | best | dev | short | all | -O0 | 31.14 | 102.90 | 2.99 | 1.41 | 8/3 | 16.06 | 15221 | 13.87 | 6.652 / 197.3 | 36 / 37 | 0 (0) | 0 / 36 | 0.869 | 326.4 | 1.6 | 23 (2.466) | ok d71ec214 |
| off-O0-dev-short-r2 | off-O0 | dev | short | all | -O0 | 31.25 | 100.57 | 2.89 | 1.33 | 8/3 | 16.20 | 15221 | 13.87 | 6.764 / 184.1 | - | - | - | - | - | 1.4 | - | ok d71ec214 |
| off-O0-opt-short | off-O0 | opt | short | all | -O0 | 31.01 | 106.35 | 3.35 | 1.32 | 8/3 | 18.10 | 11170 | 11.93 | 8.374 / 213.1 | - | - | - | - | - | 1.0 | - | ok d71ec214 |
| best-opt-short | best | opt | short | all | -O0 | 31.21 | 109.41 | 3.37 | 1.33 | 8/3 | 17.94 | 11170 | 12.30 | 8.65 / 250.8 | 21 / 55 | 0 (0) | 0 / 21 | 0.608 | 323.0 | 2.1 | 8 (0.796) | ok d71ec214 |
| best-opt-short-r2 | best | opt | short | all | -O0 | 31.06 | 108.48 | 3.38 | 1.29 | 8/3 | 17.77 | 11170 | 12.23 | 8.54 / 239.9 | 21 / 55 | 0 (0) | 0 / 21 | 0.607 | 301.9 | 12.1 | 9 (1.205) | ok d71ec214 |
| off-O0-opt-short-r2 | off-O0 | opt | short | all | -O0 | 31.04 | 106.45 | 3.28 | 1.42 | 8/3 | 17.92 | 11170 | 12.13 | 8.258 / 201.4 | - | - | - | - | - | 0.2 | - | ok d71ec214 |
| P8off-opt-long | P8off | opt | long | all | -O0 | 149.07 | 270.29 | 9.99 | 1.48 | 8/3 | 17.85 | 18011 | 15.98 | 7.151 / 223.9 | - | - | - | - | - | 1.0 | - | ok 78a2e6c2 |
| P8s1-opt-long | P8s1 | opt | long | all | -O0 | 151.69 | 274.13 | 9.99 | 1.34 | 8/3 | 18.08 | 18011 | 16.06 | 7.125 / 202.3 | - | - | - | - | - | 0.7 | - | ok 78a2e6c2 |
| P8s1-opt-long-r2 | P8s1 | opt | long | all | -O0 | 151.17 | 273.47 | 10.14 | 1.41 | 8/3 | 18.06 | 18011 | 16.45 | 7.052 / 218.8 | - | - | - | - | - | 0.7 | - | ok 78a2e6c2 |
| P8off-opt-long-r2 | P8off | opt | long | all | -O0 | 150.08 | 269.86 | 10.07 | 1.37 | 8/3 | 17.71 | 18011 | 15.89 | 6.894 / 195.3 | - | - | - | - | - | 0.5 | - | ok 78a2e6c2 |
| small-O0-dev-long | small-O0 | dev | long | 0-3 | -O0 | 189.64 | 266.39 | 9.87 | 1.46 | 4/1 | 19.09 | 23467 | 24.11 | 6.712 / 200.8 | - | - | - | - | - | 0.2 | - | ok 78a2e6c2 |
| small-O2-dev-long | small-O2 | dev | long | 0-3 | -O2 | 196.01 | 369.52 | 9.76 | 1.22 | 4/1 | 19.33 | 16617 | 89.22 | 43.924 / 1006.4 | - | - | - | - | - | 0.1 | - | ok 78a2e6c2 |
| small-best-dev-long | small-best | dev | long | 0-3 | -O0 | 144.22 | 238.66 | 9.79 | 1.36 | 4/1 | 19.18 | 23467 | 24.13 | 6.737 / 198.4 | 864 / 864 | 0 (0) | 0 / 864 | 16.571 | 527.0 | 0.5 | 27 (2.793) | ok 78a2e6c2 |
| small-O0-opt-long | small-O0 | opt | long | 0-3 | -O0 | 159.28 | 236.85 | 9.99 | 1.39 | 4/1 | 20.85 | 18011 | 21.05 | 7.737 / 209.3 | - | - | - | - | - | 0.8 | - | ok 78a2e6c2 |
| small-O2-opt-long | small-O2 | opt | long | 0-3 | -O2 | 175.18 | 348.73 | 9.96 | 1.34 | 4/1 | 21.64 | 14485 | 86.62 | 45.074 / 972.7 | - | - | - | - | - | 2.3 | - | ok 78a2e6c2 |
| small-best-opt-long | small-best | opt | long | 0-3 | -O0 | 119.89 | 215.20 | 9.97 | 1.43 | 4/1 | 21.03 | 18006 | 21.37 | 8.032 / 211.0 | 781 / 781 | 0 (0) | 0 / 781 | 14.700 | 569.7 | 0.5 | 20 (1.911) | ok 78a2e6c2 |
| theta1-dev-long | theta1 | dev | long | all | -O0 | 134.80 | 309.87 | 9.81 | 1.41 | 8/3 | 16.62 | 23455 | 20.09 | 5.953 / 177.2 | 3810 / 3810 | 0 (0) | 0 / 3810 | 54.736 | 278.4 | 4.4 | 401 (46.967) | ok 78a2e6c2 |
| theta1-opt-long | theta1 | opt | long | all | -O0 | 107.09 | 285.66 | 10.08 | 1.33 | 8/3 | 17.80 | 17991 | 17.34 | 7.474 / 215.3 | 3590 / 3590 | 0 (0) | 0 / 3590 | 53.786 | 336.2 | 0.5 | 331 (57.241) | ok 78a2e6c2 |
| P1walk-dev-long | P1walk | dev | long | all | -O0 | 144.66 | 283.73 | 9.94 | 2.12 | 8/3 | 16.62 | 23454 | 17.94 | 5.049 / 163.8 | 864 / 864 | 0 (0) | 0 / 864 | 17.112 | 259.9 | 5.1 | 47 (5.199) | ok 78a2e6c2 |
| P1walk-opt-long | P1walk | opt | long | all | -O0 | 114.19 | 257.79 | 10.10 | 2.19 | 8/3 | 18.38 | 18000 | 14.70 | 6.776 / 203.7 | 781 / 781 | 0 (0) | 0 / 781 | 15.213 | 326.4 | 0.3 | 22 (2.013) | ok 78a2e6c2 |

## Arm values (mean of the timed runs; spread = (max - min) / mean)

| arm | mode | probe | CPUs | runs | mean wall s | spread % | walls s | mean user+sys s | max peak RSS GiB |
|---|---|---|---|---|---|---|---|---|---|
| off-O0 | dev | long | all | 2 | 180.05 | 1.24 | 181.16 / 178.93 | 296.56 | 9.99 |
| off-O2 | dev | long | all | 2 | 170.45 | 0.52 | 170.89 / 170.01 | 404.79 | 9.97 |
| off-O0 | opt | long | all | 2 | 149.56 | 0.96 | 148.84 / 150.27 | 269.57 | 10.10 |
| off-O2 | opt | long | all | 2 | 142.99 | 0.10 | 142.92 / 143.06 | 389.20 | 10.21 |
| P2k2 | dev | long | all | 2 | 139.73 | 0.17 | 139.85 / 139.61 | 274.20 | 9.96 |
| P3 | dev | long | all | 2 | 139.37 | 0.35 | 139.12 / 139.61 | 273.54 | 9.95 |
| P2k4 | dev | long | all | 2 | 138.66 | 0.24 | 138.82 / 138.49 | 275.03 | 10.06 |
| P4 | dev | long | all | 2 | 139.00 | 0.42 | 138.71 / 139.29 | 272.79 | 9.93 |
| P2k2 | opt | long | all | 2 | 111.38 | 0.58 | 111.70 / 111.05 | 250.32 | 10.14 |
| P3 | opt | long | all | 2 | 111.27 | 0.13 | 111.34 / 111.19 | 250.12 | 10.18 |
| P2k4 | opt | long | all | 2 | 111.21 | 0.27 | 111.36 / 111.06 | 250.55 | 10.03 |
| P4 | opt | long | all | 2 | 111.16 | 0.16 | 111.25 / 111.07 | 248.99 | 10.14 |
| P6 | dev | long | all | 2 | 138.86 | 0.09 | 138.92 / 138.80 | 275.43 | 9.92 |
| P5 | dev | long | all | 1 | 138.99 | - | 138.99 | 272.19 | 10.03 |
| P6 | opt | long | all | 2 | 111.24 | 0.36 | 111.44 / 111.04 | 250.16 | 10.10 |
| P5 | opt | long | all | 1 | 111.45 | - | 111.45 | 250.12 | 9.99 |
| Pb | dev | long | all | 1 | 136.06 | - | 136.06 | 268.78 | 9.86 |
| P5selfc | dev | long | all | 1 | 138.97 | - | 138.97 | 273.95 | 9.86 |
| Pb | opt | long | all | 1 | 109.89 | - | 109.89 | 244.78 | 10.11 |
| P5selfc | opt | long | all | 1 | 111.57 | - | 111.57 | 248.95 | 10.14 |
| off-O0 | dev | short | all | 2 | 31.13 | 0.74 | 31.02 / 31.25 | 100.46 | 2.94 |
| best | dev | short | all | 2 | 31.23 | 0.61 | 31.33 / 31.14 | 102.99 | 2.99 |
| off-O0 | opt | short | all | 2 | 31.02 | 0.10 | 31.01 / 31.04 | 106.40 | 3.35 |
| best | opt | short | all | 2 | 31.13 | 0.48 | 31.21 / 31.06 | 108.94 | 3.38 |
| P8off | opt | long | all | 2 | 149.57 | 0.68 | 149.07 / 150.08 | 270.07 | 10.07 |
| P8s1 | opt | long | all | 2 | 151.43 | 0.34 | 151.69 / 151.17 | 273.80 | 10.14 |
| small-O0 | dev | long | 0-3 | 1 | 189.64 | - | 189.64 | 266.39 | 9.87 |
| small-O2 | dev | long | 0-3 | 1 | 196.01 | - | 196.01 | 369.52 | 9.76 |
| small-best | dev | long | 0-3 | 1 | 144.22 | - | 144.22 | 238.66 | 9.79 |
| small-O0 | opt | long | 0-3 | 1 | 159.28 | - | 159.28 | 236.85 | 9.99 |
| small-O2 | opt | long | 0-3 | 1 | 175.18 | - | 175.18 | 348.73 | 9.96 |
| small-best | opt | long | 0-3 | 1 | 119.89 | - | 119.89 | 215.20 | 9.97 |
| theta1 | dev | long | all | 1 | 134.80 | - | 134.80 | 309.87 | 9.81 |
| theta1 | opt | long | all | 1 | 107.09 | - | 107.09 | 285.66 | 10.08 |

## Baselines and the drift check against step 00

| arm | mode | 01 mean wall s | spread % | step 00 wall s | 01 against 00 | drift | repeat |
|---|---|---|---|---|---|---|---|
| off-O0 | dev | 180.05 | 1.24 | 178.33 | +0.96 % | within 3 % | runs within 2 % |
| off-O2 | dev | 170.45 | 0.52 | 169.43 | +0.60 % | within 3 % | runs within 2 % |
| off-O0 | opt | 149.56 | 0.96 | 148.58 | +0.66 % | within 3 % | runs within 2 % |
| off-O2 | opt | 142.99 | 0.10 | 141.64 | +0.95 % | within 3 % | runs within 2 % |

## D3 (thread rule) and k: block B

| mode | P2k2 (idle, k=2) | P2k4 (idle, k=4) | P3 (quiet, k=2) | P4 (ahead, k=2) |
|---|---|---|---|---|
| dev | 139.73 s (spread 0.17 %, n=2) | 138.66 s (spread 0.24 %, n=2) | 139.37 s (spread 0.35 %, n=2) | 139.00 s (spread 0.42 %, n=2) |
| opt | 111.38 s (spread 0.58 %, n=2) | 111.21 s (spread 0.27 %, n=2) | 111.27 s (spread 0.13 %, n=2) | 111.16 s (spread 0.16 %, n=2) |

| mode | P2k2 against P3 (threshold n) | P2k4 against P2k2 (n) | P4 against P2k2 (n) | P4 against P3 (n) |
|---|---|---|---|---|
| dev | not worse (1.00 %) | not worse (1.00 %) | not worse (1.00 %) | not worse (1.00 %) |
| opt | not worse (1.17 %) | not worse (1.17 %) | not worse (1.17 %) | not worse (1.00 %) |

**D3 = (b')**: P2k2 does not beat P3 beyond the noise threshold in any mode (or is worse in one). **k = 2**: P2k4 does not beat P2k2 beyond the noise threshold. P4 beats both in both modes: no.

Tier work per row (`lower wait`: queued to the tier job's start; `link wait`: lowered to the link's start):

| row | published | tier lowering CPU s | tier link CPU s | facts ms | lower wait p50 ms | link wait p50 ms | link wait p99 ms | last publication at s | pauses behind a link | their wait ms | pause p99 ms | pause max ms | slab MiB used by tier links |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| P2k2-dev-long | 863 | 17.168 | 0.287 | 256.4 | 0.11 | 0.178 | 13.691 | 122.93 | 56 | 9.327 | 6.006 | 149.8 | 5.63 |
| P2k2-dev-long-r2 | 863 | 17.123 | 0.277 | 266.5 | 0.11 | 0.18 | 7.03 | 122.94 | 45 | 5.671 | 5.969 | 155.0 | 5.62 |
| P2k4-dev-long | 861 | 17.366 | 0.270 | 265.1 | 0.11 | 0.18 | 4.07 | 121.77 | 57 | 8.472 | 5.764 | 220.7 | 5.57 |
| P2k4-dev-long-r2 | 861 | 17.123 | 0.270 | 256.5 | 0.1 | 0.172 | 14.58 | 121.77 | 62 | 8.366 | 5.789 | 152.1 | 5.60 |
| P3-dev-long | 861 | 17.217 | 0.279 | 270.8 | 0.12 | 0.175 | 1.139 | 121.77 | 41 | 5.792 | 5.705 | 163.0 | 5.60 |
| P3-dev-long-r2 | 863 | 17.261 | 0.282 | 268.2 | 0.12 | 0.177 | 1.017 | 122.93 | 28 | 4.560 | 5.953 | 160.1 | 5.63 |
| P4-dev-long | 861 | 17.076 | 0.268 | 256.2 | 0.13 | 0.179 | 13.415 | 121.77 | 64 | 10.298 | 5.909 | 148.9 | 5.59 |
| P4-dev-long-r2 | 862 | 17.135 | 0.271 | 255.7 | 0.13 | 0.18 | 6.235 | 122.84 | 42 | 6.331 | 5.905 | 148.8 | 5.62 |
| P5-dev-long | 861 | 17.219 | 0.269 | 263.5 | 0.13 | 0.172 | 1.267 | 121.77 | 37 | 5.472 | 5.941 | 147.6 | 5.61 |
| P5selfc-dev-long | 861 | 17.207 | 0.285 | 260.9 | 0.12 | 0.002 | 0.034 | 121.78 | 0 | 0.000 | 5.707 | 143.7 | 5.58 |
| P6-dev-long | 861 | 17.152 | 0.265 | 246.7 | 0.13 | 100.133 | 100.355 | 121.88 | 0 | 0.000 | 5.612 | 149.8 | 5.00 |
| P6-dev-long-r2 | 861 | 17.203 | 0.256 | 258.9 | 0.12 | 100.12 | 100.334 | 121.88 | 0 | 0.000 | 5.897 | 148.3 | 5.02 |
| Pb-dev-long | 988 | 16.414 | 0.313 | 0.0 | 0.12 | 0.174 | 0.99 | 119.46 | 31 | 3.719 | 5.803 | 159.4 | 6.04 |
| theta1-dev-long | 3810 | 54.736 | 1.067 | 278.4 | 48.56 | 0.167 | 2.032 | 117.89 | 401 | 46.967 | 5.953 | 177.2 | 21.34 |
| P2k2-opt-long | 781 | 15.583 | 0.252 | 362.1 | 0.12 | 0.174 | 4.325 | 93.09 | 30 | 5.276 | 6.889 | 214.4 | 4.96 |
| P2k2-opt-long-r2 | 781 | 15.303 | 0.255 | 369.8 | 0.09 | 0.176 | 24.809 | 93.08 | 45 | 8.648 | 7.126 | 197.9 | 4.92 |
| P2k4-opt-long | 781 | 15.367 | 0.253 | 361.0 | 0.1 | 0.169 | 3.4 | 93.08 | 33 | 4.723 | 7.106 | 203.9 | 4.94 |
| P2k4-opt-long-r2 | 781 | 15.151 | 0.248 | 347.3 | 0.1 | 0.173 | 3.054 | 93.09 | 33 | 5.405 | 7.231 | 214.5 | 4.96 |
| P3-opt-long | 781 | 15.398 | 0.251 | 332.4 | 0.13 | 0.175 | 5.16 | 93.09 | 29 | 4.277 | 7.033 | 220.4 | 4.94 |
| P3-opt-long-r2 | 781 | 15.321 | 0.252 | 318.3 | 0.12 | 0.176 | 1.927 | 93.09 | 33 | 4.050 | 7.026 | 207.4 | 4.96 |
| P4-opt-long | 781 | 15.293 | 0.248 | 308.4 | 0.13 | 0.175 | 7.578 | 93.08 | 37 | 5.994 | 7.153 | 214.9 | 4.94 |
| P4-opt-long-r2 | 781 | 15.340 | 0.242 | 363.9 | 0.12 | 0.18 | 10.999 | 93.09 | 45 | 6.164 | 6.989 | 214.2 | 4.94 |
| P5-opt-long | 781 | 15.279 | 0.252 | 305.4 | 0.12 | 0.177 | 3.1 | 93.09 | 27 | 4.647 | 7.056 | 173.9 | 4.92 |
| P5selfc-opt-long | 781 | 15.313 | 0.246 | 313.7 | 0.13 | 0.002 | 0.003 | 93.08 | 0 | 0.000 | 6.934 | 216.5 | 4.96 |
| P6-opt-long | 781 | 15.392 | 0.228 | 288.5 | 0.12 | 100.115 | 100.382 | 93.18 | 0 | 0.000 | 6.974 | 220.5 | 4.35 |
| P6-opt-long-r2 | 781 | 15.315 | 0.223 | 319.5 | 0.13 | 100.099 | 100.276 | 93.08 | 0 | 0.000 | 6.826 | 208.8 | 4.33 |
| Pb-opt-long | 836 | 14.621 | 0.257 | 0.0 | 0.12 | 0.17 | 0.488 | 91.10 | 13 | 1.704 | 6.945 | 211.4 | 5.12 |
| theta1-opt-long | 3590 | 53.786 | 1.009 | 336.2 | 456.37 | 0.168 | 18.189 | 88.99 | 331 | 57.241 | 7.474 | 215.3 | 20.12 |

## Bench jit-core peak rows (26 workloads, `--warmup 1 --runs 5 --processes 3`)

| row | id | geomean of workload medians ms | sum of medians ms | peak RSS: geomean / max MiB | load at start | all ok |
|---|---|---|---|---|---|---|
| P7packed | 01-p7packed | 88.28 | 2576 | 709.0 / 1057.8 | 1.42 | yes |
| P7fresh | 01-p7fresh | 87.05 | 2555 | 709.4 / 1047.7 | 1.29 | yes |
| P7fresh r2 | 01-p7fresh-r2 | 87.40 | 2557 | 710.8 / 1056.4 | 1.47 | yes |
| P7packed r2 | 01-p7packed-r2 | 88.21 | 2576 | 710.0 / 1063.4 | 1.41 | yes |
| P7lazy (-O2, untiered) | 01-p7lazy | 88.70 | 2575 | 712.8 / 1060.7 | 1.33 | yes |
| P8off | 01-p8off | 88.04 | 2556 | 711.7 / 1062.5 | 1.27 | yes |
| P8s1 | 01-p8s1 | 89.14 | 2575 | 712.6 / 1061.9 | 1.45 | yes |
| P8s1 r2 | 01-p8s1-r2 | 88.67 | 2570 | 712.4 / 1057.9 | 1.46 | yes |
| P8off r2 | 01-p8off-r2 | 89.24 | 2583 | 712.4 / 1063.0 | 1.28 | yes |

## Bench json-long (`json=25000 --warmup 262 --runs 10`, one process)

| run | median ms | range ms | wall s | user+sys s | peak RSS MiB | load at start | tier units published (start-up) |
|---|---|---|---|---|---|---|---|
| json-P7packed-1 | 58.5 | 51-65 | 18.74 | 36.75 | 685 | 1.39 | 83 (2) |
| json-P7fresh-1 | 62 | 54-73 | 19.07 | 37.33 | 681 | 1.28 | 83 (2) |
| json-P7lazy-1 | 69.5 | 55-90 | 18.23 | 39.69 | 690 | 1.47 | 0 (0) |
| json-P7packed-2 | 61.5 | 52-69 | 18.85 | 37.31 | 691 | 1.33 | 83 (2) |
| json-P7fresh-2 | 60.5 | 52-67 | 18.52 | 36.11 | 680 | 1.39 | 83 (2) |
| json-P7lazy-2 | 67.5 | 53-81 | 18.04 | 39.72 | 674 | 1.34 | 0 (0) |
| json-P7packed-3 | 56.5 | 50-65 | 18.81 | 36.83 | 669 | 1.27 | 83 (2) |
| json-P7fresh-3 | 61 | 49-67 | 18.57 | 36.43 | 693 | 1.19 | 83 (2) |
| json-P7lazy-3 | 62 | 52-66 | 17.91 | 39.15 | 689 | 1.46 | 0 (0) |
| json-P7packed-4 | 58.5 | 53-68 | 18.43 | 36.33 | 686 | 1.36 | 83 (2) |
| json-P7fresh-4 | 61 | 53-65 | 18.74 | 36.71 | 674 | 1.25 | 83 (2) |
| json-P7lazy-4 | 70 | 54-85 | 18.15 | 40.36 | 693 | 1.32 | 0 (0) |
| json-P7packed-5 | 57.5 | 53-67 | 18.52 | 36.38 | 672 | 1.25 | 83 (2) |
| json-P7fresh-5 | 60.5 | 51-64 | 18.63 | 36.64 | 672 | 1.18 | 83 (2) |
| json-P7lazy-5 | 61.5 | 52-66 | 17.90 | 39.21 | 682 | 1.39 | 0 (0) |

| arm | pooled median ms | iterations | run medians ms | spread % |
|---|---|---|---|---|
| P7packed | 58.5 | 50 | 58.5 61.5 56.5 58.5 57.5 | 5.13 |
| P7fresh | 61.0 | 50 | 62 60.5 61 61 60.5 | 1.64 |
| P7lazy | 64.5 | 50 | 69.5 67.5 62 70 61.5 | 8.53 |

## D2: the layout cost (P7)

- jit-core, geomean of per-workload ratios fresh / packed: pairs 0.9861 and 0.9909, mean **0.9885** (spread 0.49 %).
- json-long, pooled medians: fresh 61.0 ms / packed 58.5 ms = **1.0427** (spread 5.13 %).
- layout cost = max of the two - 1 = **+4.27 %**; threshold max(2 %, 2 x spread) = 10.26 %.
| mode | P6 (pause:100) | P5 (fresh) | P6 against P5 (n) |
|---|---|---|---|
| dev | 138.86 s (spread 0.09 %, n=2) | 139.24 s (spread 0.45 %, n=3) | not worse (1.00 %) |
| opt | 111.24 s (spread 0.36 %, n=2) | 111.33 s (spread 0.23 %, n=3) | not worse (1.00 %) |

**D2 = (a)**: the layout cost is within max(2 %, 2 x its spread).

## Bar 4 (steady state) on P7's rows

| arm | jit-core ratio to lazy -O2 (per run) | mean | <= 1.10 |
|---|---|---|---|
| P7packed | 0.9952 / 0.9945 | 0.9948 | PASS |
| P7fresh | 0.9814 / 0.9854 | 0.9834 | PASS |

## GO / NO-GO per use (recorded; no verdict stops the series, U3)

| use | bar | chosen arm | sampler cost (P8) | arm + sampler | limit 1 | limit 2 | result |
|---|---|---|---|---|---|---|---|
| A-opt | bar 1: long wall | 111.33 | +1.24 % | 112.71 | 127.51 (00's 126.31 x 142.99 / 141.64) | 135.84 | PASS |
| A-opt | bar 3: short wall <= 1.05 x untiered -O0 | 31.13 |  |  | 32.58 (own off-O0 short 31.02) |  | PASS |
| A-opt | bar 5: peak RSS <= 12 GiB and <= untiered -O0 + 1 GiB | 10.18 GiB |  |  | 11.08 GiB (own off-O0 10.08) | 12 GiB | PASS |
| A-dev | bar 2: long wall | 139.24 | +1.24 % | 140.97 | 160.88 (00's 159.35 x 180.05 / 178.33) | 162.04 | PASS |
| A-dev | bar 3: short wall <= 1.05 x untiered -O0 | 31.23 |  |  | 32.69 (own off-O0 short 31.13) |  | PASS |
| A-dev | bar 5: peak RSS <= 12 GiB and <= untiered -O0 + 1 GiB | 10.03 GiB |  |  | 10.95 GiB (own off-O0 9.95) | 12 GiB | PASS |

Bar 4 is the table above (the chosen placement's P7 row) with json-long below; bar 6 is the `check` column of every row and block H.

| arm | json-long pooled median ms | ratio to lazy -O2 | <= 1.05 |
|---|---|---|---|
| P7packed | 58.5 | 0.9070 | PASS |
| P7fresh | 61.0 | 0.9457 | PASS |
| P7lazy (-O2) | 64.5 | 1 |  |

## 4 CPUs (`taskset -c 0-3`; reported, not a veto)

| mode | small-O0 | small-O2 | small-best (k = 1) | limits | verdict |
|---|---|---|---|---|---|
| dev | 189.64 s (one run) | 196.01 s (one run) | 144.22 s (one run) | bar 2: 169.46 and 170.68 | would pass (before the sampler's cost) |
| opt | 159.28 s (one run) | 175.18 s (one run) | 119.89 s (one run) | bar 1: 156.22 and 166.42 | would pass (before the sampler's cost) |

## P8: the cost of a 1 ms sampler with no consumer

- self-build (opt, -O0): P8s1 / P8off = pairs 1.0176, 1.0073; mean ratio - 1 = **+1.24 %** (spread of the off rows 0.68 %, of the sampled rows 0.34 %). Samples per run: 29090 / 28893; overruns: 87502 / 86702.
- jit-core geomean (lazy -O2): P8s1 / P8off = pairs 1.0125, 0.9936; mean ratio - 1 = **+0.30 %**.

## Block H: correctness on Bench (forced tiering, drain at exit; untimed)

| arm | processes | ok | tier units published | abandoned | of them ABI | environment | failures |
|---|---|---|---|---|---|---|---|
| P1bench | 27 | 26 | 2709 | 0 | 0 | ECO_PROTO_TIER=all ECO_PROTO_TIER_PLACE=fresh ECO_PROTO_TIER_THREADS=idle ECO_PROTO_TIER_K=2 ECO_PROTO_TIER_DRAIN=1 ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json ECO_GC_WALK_CHECK=1 | string-search-split-rope: status 134 |
| P1rtdyld | 27 | 26 | 2709 | 0 | 0 | ECO_PROTO_TIER=all ECO_PROTO_TIER_PLACE=fresh ECO_PROTO_TIER_THREADS=idle ECO_PROTO_TIER_K=2 ECO_PROTO_TIER_DRAIN=1 ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json ECO_GC_WALK_CHECK=1 ECO_JIT_LINKER=rtdyld | string-search-split-rope: status 134 |

## The chosen arm

```json
{
  "threads": "quiet",
  "k": 2,
  "place": "fresh",
  "D3": "b'",
  "D3_why": "P2k2 does not beat P3 beyond the noise threshold in any mode (or is worse in one)",
  "k_why": "P2k4 does not beat P2k2 beyond the noise threshold",
  "P4_beats_both_in_both_modes": false,
  "D2": "a",
  "D2_why": "the layout cost is within max(2 %, 2 x its spread)",
  "layout_cost": 0.042735042735042805,
  "layout_threshold": 0.10256410256410256
}
```

## Notes that the tables do not show

- **Bar 5 against step 00's values** (11.07 GiB opt, 10.97 GiB dev): the chosen arm's largest peak
  RSS is 10.18 GiB (opt) and 10.03 GiB (dev); both pass.
- **D13** stayed (a) in step 00, so `Pb` (`FACTS=base`, hot list b) is information, one run per
  mode: 136.06 s dev and 109.89 s opt, against 139.24 s and 111.33 s for the chosen arm (-2.3 % and
  -1.3 %). It tiers more units (988 and 836 against 861 and 781) and builds no tier facts.
- **R-A's control** (`P5selfc`, the tier thread links its own object): 138.97 s dev, 111.57 s opt,
  no different from thread 0 linking (139.24 s, 111.33 s). With thread 0 linking, 27 to 64 demand
  pauses per run waited behind a tier link, 4 to 10 ms in total.
- **theta (information for step 09, one run per mode).** Step 00's model at theta = 1 ms gives hot
  lists of 3,810 (dev) and 3,590 (opt) units against 864 and 781 at 10 ms. Tiering them with the
  chosen arm: 134.80 s dev and 107.09 s opt, that is -3.2 % and -3.8 % against the 10 ms lists,
  for +36 s of user+sys CPU (309.9 s against 273.5 s dev; 285.7 s against 250.1 s opt), about
  54 s of tier lowering CPU against 17 s and 15 s, and 21 MiB of tier code against 5.6 MiB. In
  opt mode the median wait of a tier job for a thread rose from 0.1 ms to 456 ms (k = 2 is busy).
  Still optimistic (oracle list). The lists are in `/tmp/ecorun/tier-build/step01/theta1/`.
- **The sampler's period.** With `ECO_PROTO_SAMPLER=1000` the self-build took about 29,000
  signals and 87,000 overruns: the per-thread CPU-time timer fires on the scheduler tick, so the
  mutator got one signal per 4 ms of its CPU time, not one per 1 ms. The measured cost (+1.24 % on
  the self-build, +0.30 % on jit-core) is the cost of a 4 ms sampler asked for at 1 ms.
- **P8 legs** (script tests with `ECO_PROTO_SAMPLER=100`, on the prototype build before the tree
  was restored): `run-eco-run-tests` 109 cases, 0 failed, with and without the sampler. The quick
  list through `aot-e2e-runner --engine=eco-run --mlir-from=jit` gave 138 pass and 20 fail in both
  runs; the 20 are "no current JIT-suite MLIR: run build/test/test first" (not run in this
  series), the same set in both. No breakage attributable to the sampler; no `EINTR` evidence
  either way, because these programs are short (a 100 us probe on `fib=30` took 7 samples).
- **Block H's one failure is not the prototype's.** `string-search-split-rope=2900` aborts under
  the tiny nursery with `[gc] FATAL: tenure grant: exhausted (the per-class survivor histogram is
  wrong) (class 3, 0 / 0)`. The stock `eco-run` of the tree aborts the same way at `-O0` and
  `-O2`, with and without the walk check, and so does the prototype binary with tiering off. With
  forced tiering, the walk check and the default heap the workload passes (108 units published).
  Controls: `/tmp/ecorun/tier-build/step01/rope/`.
- **`P1walk`** (chosen arm, `ECO_GC_WALK_CHECK=1`, untimed): dev 864 and opt 781 units published,
  outputs equal to the fixed point.
- The P7 peak rows ran 158 processes per arm; every one published tier-1 units (none with 0).
- json-long's untiered `-O2` rows were bimodal in this session (run medians 61.5 to 70 ms, pooled
  64.5 ms; step 00: 62.0 ms), so the json ratios to lazy carry an 8.5 % spread.
- The short probe's untiered walls (31.13 s dev, 31.02 s opt) are 3 % and 6 % above step 00's
  single runs (30.16 s, 29.21 s). Bar 3 uses this session's own rows.
