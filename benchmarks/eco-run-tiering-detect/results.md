# Detector comparison, phase 6.5: results

Produced by `detect-analyse.py tables` from the rows `detect-run.py` took on 2026-12-19
(`devbox-i5-12600h`, 12 CPUs; every run behind the load gate, 1-minute load below 1.5, listed).
Every run is in `runs.csv` (360 rows: 34 calibration, 326 others; all outputs checked, none
failed). The plan, the rule and the reading of these tables:
`plans/eco-run-tiering-06x5-counting-detector.md`, "Decision record".

Binaries: `eco-run-tiertest` sha256 c0716835d4f10657..., `eco-run` 289a220911dbd888... (the two
`rb9` rows); the calibration rows ran on the build before the threshold was frozen
(580e9a138653238b..., thresholds given explicitly). Inputs: `compiler.mlir` 78a2e6c2c2b738fe...,
`compiler-dev.mlir` 2f13471e4fd5bfac..., `bench-opt.mlir` 88aecd0ab76abc62..., `LongCalls.mlir`
71cb5b6483784932..., `ShortCalls.mlir` 7f4bf92bd8fa370e... (arguments `3000 44`).

W3's reference set is empty (no unit holds 10 ms of sampled CPU in the median of its sample-only
runs), so precision and recall are not evaluated there. W4's accuracy rows sum over the 26
workloads, one process each.

N_cal = 102400, N_eq = 102400, W6c = {'bench': 'list-fold'}, W6d = {'bench': 'kernel-callbacks'}

## Primary table

| workload | figure | off-O0 | off-O2 | sample | count | d = count/sample - 1 | n | reading |
|---|---|---|---|---|---|---|---|---|
| W1 | s wall | 149.48 | 141.25 | 108.18 | 106.22 | -1.8 % | 1.9 % | no different |
| W2 | s wall | 177.99 | 169.73 | 133.86 | 132.89 | -0.7 % | 2.3 % | no different |
| W3 | s wall | 30.32 | 65.00 | 30.52 | 31.07 | +1.8 % | 4.3 % | no different |
| W4 | ms geomean (held-out half) | 169.66 | 77.99 | 80.97 | 94.51 | +16.7 % | 11.3 % | worse |
| W5 | ms median | 68 | 60 | 62.50 | 64 | +2.4 % | 26.6 % | no different |

The word by the rule (W1, W3, W4, W5): **worse**

## Every arm

| workload | cpus | row | runs | median | spread | user+sys s | peak RSS MiB | picked | tiered | tier lowering s | facts s | first publish s after main | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| W1 | 12 | off-O0 | 150.71, 149.48, 148.32 | 149.48 | 1.6 % | 267.47 | 10242 | - | 0 | 0 | - | - | 1.13, 1.32, 1.32 |
| W1 | 12 | off-O2 | 142.28, 140.63, 141.25 | 141.25 | 1.2 % | 383.43 | 10336 | - | 0 | 0 | - | - | 1.28, 1.27, 1.29 |
| W1 | 12 | sample | 108.70, 108.18, 107.69 | 108.18 | 0.9 % | 246.52 | 10322 | 845 | 817 | 15.52 | 1.45 | 4.32 | 1.38, 1.49, 1.46 |
| W1 | 12 | count | 106.11, 106.79, 106.22 | 106.22 | 0.6 % | 257.85 | 10382 | 2095 | 2095 | 25.15 | 1.47 | 4.23 | 1.40, 1.35, 1.49 |
| W1 | 12 | sample-only | 148.26, 149.68, 149.49 | 149.49 | 0.9 % | 269.16 | 10288 | 0 | 0 | 0 | 0.00 | - | 1.37, 1.34, 1.40 |
| W1 | 12 | count-only | 150.14, 150.83, 150.35 | 150.35 | 0.5 % | 271.67 | 10334 | 0 | 0 | 0 | 0.00 | - | 1.46, 1.39, 1.36 |
| W1 | 12 | count-eq | 106.72, 106.90, 106.59 | 106.72 | 0.3 % | 257.16 | 10381 | 2095 | 2095 | 24.93 | 1.48 | 4.24 | 1.33, 1.44, 1.28 |
| W1 | 12 | count-loops | 105.06, 104.82, 106.18 | 105.06 | 1.3 % | 263.65 | 10328 | 2390 | 2390 | 32.69 | 1.46 | 4.27 | 1.34, 1.45, 1.46 |
| W1 | 12 | count-loops-only | 149.77, 151.52, 151.37 | 151.37 | 1.2 % | 271.86 | 10260 | 0 | 0 | 0 | 0.00 | - | 1.48, 1.39, 1.35 |
| W1 | 4 | off-O0 | 159.37, 157.80, 157.51 | 157.80 | 1.2 % | 234.60 | 10172 | - | 0 | 0 | - | - | 1.44, 1.40, 1.34 |
| W1 | 4 | sample | 118.57, 118.10, 117.79 | 118.10 | 0.7 % | 211.86 | 10220 | 842 | 816 | 14.76 | 1.41 | 3.56 | 1.37, 1.47, 1.49 |
| W1 | 4 | count | 115.85, 116.78, 116.87 | 116.78 | 0.9 % | 219.05 | 10349 | 2098 | 2098 | 23.73 | 1.40 | 4.74 | 1.33, 1.39, 1.28 |
| W2 | 12 | off-O0 | 178.75, 177.92, 177.99 | 177.99 | 0.5 % | 292.59 | 10189 | - | 0 | 0 | - | - | 1.47, 1.32, 1.47 |
| W2 | 12 | off-O2 | 171.25, 168.81, 169.73 | 169.73 | 1.4 % | 403.34 | 10219 | - | 0 | 0 | - | - | 1.30, 1.27, 1.45 |
| W2 | 12 | sample | 133.86, 133.98, 133.00 | 133.86 | 0.7 % | 269.30 | 10282 | 959 | 933 | 16.54 | 1.31 | 3.34 | 1.34, 1.47, 1.44 |
| W2 | 12 | count | 133.73, 132.89, 132.20 | 132.89 | 1.2 % | 279.82 | 10342 | 2922 | 2922 | 27.05 | 1.31 | 4.66 | 1.42, 1.44, 1.32 |
| W2 | 12 | sample-only | 179.91, 178.36, 177.54 | 178.36 | 1.3 % | 293.85 | 10224 | 0 | 0 | 0 | 0.00 | - | 1.34, 1.32, 1.38 |
| W2 | 12 | count-only | 180.05, 180.56, 181.05 | 180.56 | 0.6 % | 297.19 | 10128 | 0 | 0 | 0 | 0.00 | - | 1.32, 1.38, 1.29 |
| W3 | 12 | off-O0 | 30.18, 30.55, 30.78, 30.32, 29.94 | 30.32 | 2.8 % | 104.52 | 3368 | - | 0 | 0 | - | - | 1.48, 1.41, 1.27, 1.33, 1.41 |
| W3 | 12 | off-O2 | 64.96, 65.00, 68.44, 65.45, 64.95 | 65.00 | 5.4 % | 231.57 | 3111 | - | 0 | 0 | - | - | 1.41, 1.33, 1.38, 1.36, 1.32 |
| W3 | 12 | sample | 30.52, 30.49, 31.00, 30.48, 30.75 | 30.52 | 1.7 % | 106.83 | 3407 | 5 | 5 | 0.09 | 1.49 | 4.03 | 1.33, 1.40, 1.37, 1.40, 1.48 |
| W3 | 12 | count | 30.78, 31.45, 31.07, 31.10, 30.97 | 31.07 | 2.2 % | 107.42 | 3437 | 26 | 26 | 0.25 | 1.47 | 4.34 | 1.38, 1.37, 1.30, 1.40, 1.37 |
| W3 | 12 | sample-only | 30.21, 30.38, 30.56, 30.11, 30.11 | 30.21 | 1.5 % | 104.35 | 3391 | 0 | 0 | 0 | 0.00 | - | 1.31, 1.40, 1.32, 1.27, 1.34 |
| W3 | 12 | count-only | 30.92, 30.68, 30.58, 30.94, 30.48 | 30.68 | 1.5 % | 105.28 | 3396 | 0 | 0 | 0 | 0.00 | - | 1.28, 1.39, 1.44, 1.36, 1.49 |
| W3 | 4 | off-O0 | 38.19, 37.99, 37.90 | 37.99 | 0.8 % | 73.07 | 2972 | - | 0 | 0 | - | - | 1.31, 1.34, 1.47 |
| W3 | 4 | sample | 38.23, 38.15, 38.34 | 38.23 | 0.5 % | 75.01 | 3012 | 5 | 4 | 0.05 | 1.39 | 4.78 | 1.45, 1.31, 1.29 |
| W3 | 4 | count | 38.35, 38.32, 38.76 | 38.35 | 1.1 % | 75.49 | 3117 | 26 | 26 | 0.20 | 1.38 | 4.81 | 1.31, 1.37, 1.49 |
| W4 | 12 | off-O0 | 170.61, 169.50, 169.10, 170.14, 169.66 | 169.66 | 0.9 % | 730.69 | 1048 | 0 | 0 | 0 | - | - | 1.14, 1.41, 1.44, 1.37, 1.27 |
| W4 | 12 | off-O2 | 77.83, 76.94, 79.25, 77.99, 78.35 | 77.99 | 3.0 % | 780.47 | 1059 | 0 | 0 | 0 | - | - | 1.32, 1.49, 1.30, 1.32, 1.37 |
| W4 | 12 | sample | 80.97, 81.20, 77.99, 78.14, 82.56 | 80.97 | 5.6 % | 696.23 | 1055 | 113 | 112 | 2.83 | - | - | 1.46, 1.31, 1.45, 1.28, 1.31 |
| W4 | 12 | count | 94.09, 98.14, 94.51, 95.09, 93.10 | 94.51 | 5.3 % | 701.98 | 1062 | 140 | 140 | 2.07 | - | - | 1.38, 1.37, 1.49, 1.41, 1.47 |
| W4 | 12 | sample-only | 169.60, 171.30, 172.17, 170.87, 171.22 | 171.22 | 1.5 % | 733.14 | 1045 | 0 | 0 | 0 | - | - | 1.48, 1.34, 1.39, 1.46, 1.36 |
| W4 | 12 | count-only | 172.37, 174.19, 173.78, 174.15, 173.59 | 173.78 | 1.1 % | 735.05 | 1049 | 0 | 0 | 0 | - | - | 1.28, 1.39, 1.39, 1.27, 1.33 |
| W4 | 12 | count-loops | 75.50, 78.06, 76.32 | 76.32 | 3.4 % | 699.39 | 1062 | 193 | 193 | 3.91 | - | - | 1.30, 1.33, 1.32 |
| W4 | 12 | count-loops-only | 177.01, 177.28, 177.24 | 177.24 | 0.2 % | 734.82 | 1040 | 0 | 0 | 0 | - | - | 1.43, 1.41, 1.48 |
| W5 | 12 | off-O0 | 65.50, 76, 68, 72.50, 65 | 68 | 16.2 % | 39.26 | 687 | - | 0 | 0 | - | - | 1.35, 1.22, 1.23, 1.36, 1.25 |
| W5 | 12 | off-O2 | 60, 60, 63, 59.50, 62.50 | 60 | 5.8 % | 38.86 | 686 | - | 0 | 0 | - | - | 1.28, 1.32, 1.31, 1.28, 1.18 |
| W5 | 12 | sample | 62.50, 58.50, 64.50, 63.50, 62 | 62.50 | 9.6 % | 38.31 | 689 | 8 | 8 | 0.16 | 0.17 | 0.68 | 1.20, 1.39, 1.46, 1.48, 1.14 |
| W5 | 12 | count | 64, 64, 60, 63, 68.50 | 64 | 13.3 % | 38.65 | 693 | 9 | 9 | 0.06 | 0.18 | 0.43 | 1.20, 1.30, 1.34, 1.37, 1.10 |
| W5 | 12 | sample-only | 67.50, 65.50, 65.50, 67, 67 | 67 | 3.0 % | 38.87 | 680 | 0 | 0 | 0 | 0.00 | - | 1.16, 1.31, 1.41, 1.27, 1.48 |
| W5 | 12 | count-only | 66, 63, 67.50, 65, 76 | 66 | 19.7 % | 38.86 | 685 | 0 | 0 | 0 | 0.00 | - | 1.11, 1.28, 1.30, 1.19, 1.35 |
| W5 | 12 | count-loops | 62, 63.50, 67 | 63.50 | 7.9 % | 38.47 | 703 | 13 | 13 | 0.17 | 0.20 | 0.40 | 1.08, 1.30, 1.43 |
| W5 | 12 | count-loops-only | 67.50, 64.50, 68 | 67.50 | 5.2 % | 39.23 | 683 | 0 | 0 | 0 | 0.00 | - | 1.30, 1.30, 1.33 |
| W6a | 12 | off-O0 | 8.56, 8.57, 8.57 | 8.57 | 0.1 % | 8.68 | 87 | - | 0 | 0 | - | - | 1.39, 1.11, 1.12 |
| W6a | 12 | off-O2 | 5.22, 5.24, 5.23 | 5.23 | 0.4 % | 5.53 | 96 | - | 0 | 0 | - | - | 1.33, 1.09, 1.47 |
| W6a | 12 | sample | 5.58, 5.60, 5.60 | 5.60 | 0.4 % | 5.72 | 92 | 1 | 1 | 0.01 | 0.00 | 0.06 | 1.30, 1.18, 1.44 |
| W6a | 12 | count | 8.62, 8.65, 8.62 | 8.62 | 0.3 % | 8.74 | 87 | 0 | 0 | 0 | 0.00 | - | 1.27, 1.16, 1.40 |
| W6a | 12 | sample-only | 8.66, 8.67, 8.67 | 8.67 | 0.1 % | 8.77 | 88 | 0 | 0 | 0 | 0.00 | - | 1.23, 1.14, 1.08 |
| W6a | 12 | count-only | 8.63, 8.63, 8.64 | 8.63 | 0.1 % | 8.73 | 88 | 0 | 0 | 0 | 0.00 | - | 1.21, 1.12, 1.14 |
| W6a | 12 | count-loops | 5.54, 5.55, 5.58 | 5.55 | 0.7 % | 5.65 | 92 | 1 | 1 | 0.01 | 0.00 | 0.05 | 1.45, 1.35, 1.27 |
| W6a | 12 | count-loops-only | 8.57, 8.57, 8.59 | 8.57 | 0.2 % | 8.67 | 88 | 0 | 0 | 0 | 0.00 | - | 1.41, 1.32, 1.25 |
| W6b | 12 | off-O0 | 3.70, 3.67, 3.68, 3.88, 3.70 | 3.70 | 5.7 % | 4.19 | 107 | - | 0 | 0 | - | - | 1.34, 1.19, 1.15, 1.26, 1.13 |
| W6b | 12 | off-O2 | 2.32, 2.30, 2.29, 2.24, 2.33 | 2.30 | 3.9 % | 3.40 | 121 | - | 0 | 0 | - | - | 1.34, 1.17, 1.13, 1.24, 1.12 |
| W6b | 12 | sample | 3.78, 3.67, 3.89, 3.71, 3.71 | 3.71 | 5.9 % | 4.22 | 115 | 2 | 1 | 0.01 | 0.01 | 0.07 | 1.31, 1.24, 1.13, 1.24, 1.17 |
| W6b | 12 | count | 4.25, 4.09, 4.18, 4.26, 4.20 | 4.20 | 4.0 % | 4.68 | 114 | 1 | 1 | 0.00 | 0.01 | 0.06 | 1.29, 1.22, 1.28, 1.22, 1.17 |
| W6b | 12 | sample-only | 3.70, 3.68, 3.76, 3.89, 3.67 | 3.70 | 5.9 % | 4.17 | 108 | 0 | 0 | 0 | 0.00 | - | 1.29, 1.20, 1.16, 1.20, 1.16 |
| W6b | 12 | count-only | 4.19, 4.22, 4.23, 4.09, 4.13 | 4.19 | 3.3 % | 4.68 | 109 | 0 | 0 | 0 | 0.00 | - | 1.26, 1.20, 1.16, 1.19, 1.14 |
| W6b | 12 | count-loops | 4.76, 4.94, 4.87 | 4.87 | 3.7 % | 5.36 | 112 | 2 | 1 | 0.02 | 0.01 | 0.06 | 1.21, 1.18, 1.15 |
| W6b | 12 | count-loops-only | 4.76, 4.75, 4.76 | 4.76 | 0.2 % | 5.23 | 108 | 0 | 0 | 0 | 0.00 | - | 1.19, 1.16, 1.14 |
| W6c | 12 | off-O0 | 69, 68, 68, 69, 68 | 68 | 1.5 % | 7.53 | 753 | - | 0 | 0 | - | - | 1.12, 1.15, 1.45, 1.35, 1.27 |
| W6c | 12 | off-O2 | 42, 39, 40, 39, 39 | 39 | 7.7 % | 8.54 | 768 | - | 0 | 0 | - | - | 1.19, 1.14, 1.45, 1.35, 1.27 |
| W6c | 12 | sample | 62, 53, 66, 39, 64 | 62 | 43.5 % | 7.64 | 767 | 2 | 2 | 0.06 | 0.22 | 0.40 | 1.19, 1.16, 1.39, 1.35, 1.32 |
| W6c | 12 | count | 68, 67, 66, 64, 65 | 66 | 6.1 % | 7.42 | 758 | 0 | 0 | 0 | 0.00 | - | 1.19, 1.16, 1.39, 1.32, 1.32 |
| W6c | 12 | sample-only | 65, 66, 69, 69, 65 | 66 | 6.1 % | 7.41 | 751 | 0 | 0 | 0 | 0.00 | - | 1.18, 1.15, 1.14, 1.32, 1.32 |
| W6c | 12 | count-only | 68, 68, 73, 67, 67 | 68 | 8.8 % | 7.38 | 753 | 0 | 0 | 0 | 0.00 | - | 1.18, 1.15, 1.45, 1.32, 1.32 |
| W6c | 12 | count-loops | 41, 66, 44 | 44 | 56.8 % | 7.63 | 776 | 2 | 2 | 0.07 | 0.18 | 0.37 | 1.13, 1.13, 1.12 |
| W6c | 12 | count-loops-only | 67, 66, 66 | 66 | 1.5 % | 7.43 | 752 | 0 | 0 | 0 | 0.00 | - | 1.13, 1.12, 1.11 |
| W6d | 12 | off-O0 | 160, 156, 156, 155, 163 | 156 | 5.1 % | 8.89 | 864 | - | 0 | 0 | - | - | 1.25, 1.32, 1.48, 1.38, 1.42 |
| W6d | 12 | off-O2 | 88, 98, 90, 91, 93 | 91 | 11.0 % | 10.04 | 880 | - | 0 | 0 | - | - | 1.25, 1.32, 1.48, 1.38, 1.39 |
| W6d | 12 | sample | 94, 96, 98, 97, 108 | 97 | 14.4 % | 9.23 | 868 | 9 | 9 | 0.28 | 0.20 | 0.43 | 1.23, 1.26, 1.41, 1.35, 1.29 |
| W6d | 12 | count | 152, 150, 150, 149, 147 | 150 | 3.3 % | 9.21 | 869 | 12 | 12 | 0.16 | 0.21 | 0.41 | 1.23, 1.26, 1.41, 1.32, 1.48 |
| W6d | 12 | sample-only | 156, 156, 162, 160, 164 | 160 | 5.0 % | 8.90 | 855 | 0 | 0 | 0 | 0.00 | - | 1.29, 1.48, 1.29, 1.32, 1.48 |
| W6d | 12 | count-only | 160, 170, 165, 164, 164 | 164 | 6.1 % | 8.91 | 861 | 0 | 0 | 0 | 0.00 | - | 1.29, 1.48, 1.29, 1.29, 1.42 |
| W6d | 12 | count-loops | 89, 88, 89 | 89 | 1.1 % | 9.24 | 880 | 18 | 18 | 0.34 | 0.20 | 0.38 | 1.11, 1.10, 1.34 |
| W6d | 12 | count-loops-only | 174, 174, 171 | 174 | 1.7 % | 8.95 | 856 | 0 | 0 | 0 | 0.00 | - | 1.10, 1.34, 1.34 |

## Readings of every pair (d against the first arm; n = max(1 %, 2 x the larger spread))

| workload | cpus | pair | d (figure) | n | reading | d (wall) | d (user+sys) |
|---|---|---|---|---|---|---|---|
| W1 | 12 | count / sample | -1.8 % | 1.9 % | no different | -1.8 % | +4.6 % |
| W1 | 12 | sample-only / off-O0 | +0.0 % | 3.2 % | no different | +0.0 % | +0.6 % |
| W1 | 12 | count-only / off-O0 | +0.6 % | 3.2 % | no different | +0.6 % | +1.6 % |
| W1 | 12 | count-only / sample-only | +0.6 % | 1.9 % | no different | +0.6 % | +0.9 % |
| W1 | 12 | sample / off-O0 | -27.6 % | 3.2 % | better | -27.6 % | -7.8 % |
| W1 | 12 | count / off-O0 | -28.9 % | 3.2 % | better | -28.9 % | -3.6 % |
| W1 | 12 | sample / off-O2 | -23.4 % | 2.3 % | better | -23.4 % | -35.7 % |
| W1 | 12 | count / off-O2 | -24.8 % | 2.3 % | better | -24.8 % | -32.8 % |
| W1 | 12 | count-eq / sample | -1.3 % | 1.9 % | no different | -1.3 % | +4.3 % |
| W1 | 12 | count-loops / sample | -2.9 % | 2.6 % | better | -2.9 % | +6.9 % |
| W1 | 12 | count-loops / count | -1.1 % | 2.6 % | no different | -1.1 % | +2.2 % |
| W1 | 12 | count-loops-only / off-O0 | +1.3 % | 3.2 % | no different | +1.3 % | +1.6 % |
| W1 | 12 | count-loops-only / count-only | +0.7 % | 2.3 % | no different | +0.7 % | +0.1 % |
| W1 | 4 | count / sample | -1.1 % | 1.7 % | no different | -1.1 % | +3.4 % |
| W1 | 4 | sample / off-O0 | -25.2 % | 2.4 % | better | -25.2 % | -9.7 % |
| W1 | 4 | count / off-O0 | -26.0 % | 2.4 % | better | -26.0 % | -6.6 % |
| W2 | 12 | count / sample | -0.7 % | 2.3 % | no different | -0.7 % | +3.9 % |
| W2 | 12 | sample-only / off-O0 | +0.2 % | 2.7 % | no different | +0.2 % | +0.4 % |
| W2 | 12 | count-only / off-O0 | +1.4 % | 1.1 % | worse | +1.4 % | +1.6 % |
| W2 | 12 | count-only / sample-only | +1.2 % | 2.7 % | no different | +1.2 % | +1.1 % |
| W2 | 12 | sample / off-O0 | -24.8 % | 1.5 % | better | -24.8 % | -8.0 % |
| W2 | 12 | count / off-O0 | -25.3 % | 2.3 % | better | -25.3 % | -4.4 % |
| W2 | 12 | sample / off-O2 | -21.1 % | 2.9 % | better | -21.1 % | -33.2 % |
| W2 | 12 | count / off-O2 | -21.7 % | 2.9 % | better | -21.7 % | -30.6 % |
| W3 | 12 | count / sample | +1.8 % | 4.3 % | no different | +1.8 % | +0.6 % |
| W3 | 12 | sample-only / off-O0 | -0.4 % | 5.5 % | no different | -0.4 % | -0.2 % |
| W3 | 12 | count-only / off-O0 | +1.2 % | 5.5 % | no different | +1.2 % | +0.7 % |
| W3 | 12 | count-only / sample-only | +1.6 % | 3.0 % | no different | +1.6 % | +0.9 % |
| W3 | 12 | sample / off-O0 | +0.7 % | 5.5 % | no different | +0.7 % | +2.2 % |
| W3 | 12 | count / off-O0 | +2.5 % | 5.5 % | no different | +2.5 % | +2.8 % |
| W3 | 12 | sample / off-O2 | -53.0 % | 10.7 % | better | -53.0 % | -53.9 % |
| W3 | 12 | count / off-O2 | -52.2 % | 10.7 % | better | -52.2 % | -53.6 % |
| W3 | 4 | count / sample | +0.3 % | 2.3 % | no different | +0.3 % | +0.6 % |
| W3 | 4 | sample / off-O0 | +0.6 % | 1.5 % | no different | +0.6 % | +2.7 % |
| W3 | 4 | count / off-O0 | +0.9 % | 2.3 % | no different | +0.9 % | +3.3 % |
| W4 | 12 | count / sample | +16.7 % | 11.3 % | worse | +3.2 % | +0.8 % |
| W4 | 12 | sample-only / off-O0 | +0.9 % | 3.0 % | no different | +1.0 % | +0.3 % |
| W4 | 12 | count-only / off-O0 | +2.4 % | 2.1 % | worse | +1.5 % | +0.6 % |
| W4 | 12 | count-only / sample-only | +1.5 % | 3.0 % | no different | +0.6 % | +0.3 % |
| W4 | 12 | sample / off-O0 | -52.3 % | 11.3 % | better | -25.0 % | -4.7 % |
| W4 | 12 | count / off-O0 | -44.3 % | 10.7 % | better | -22.5 % | -3.9 % |
| W4 | 12 | sample / off-O2 | +3.8 % | 11.3 % | no different | -11.2 % | -10.8 % |
| W4 | 12 | count / off-O2 | +21.2 % | 10.7 % | worse | -8.4 % | -10.1 % |
| W4 | 12 | count-loops / sample | -5.7 % | 11.3 % | no different | -0.1 % | +0.5 % |
| W4 | 12 | count-loops / count | -19.2 % | 10.7 % | better | -3.2 % | -0.4 % |
| W4 | 12 | count-loops-only / off-O0 | +4.5 % | 1.8 % | worse | +1.9 % | +0.6 % |
| W4 | 12 | count-loops-only / count-only | +2.0 % | 2.1 % | no different | +0.4 % | -0.0 % |
| W5 | 12 | count / sample | +2.4 % | 26.6 % | no different | +0.9 % | +0.9 % |
| W5 | 12 | sample-only / off-O0 | -1.5 % | 32.4 % | no different | -0.7 % | -1.0 % |
| W5 | 12 | count-only / off-O0 | -2.9 % | 39.4 % | no different | -1.6 % | -1.0 % |
| W5 | 12 | count-only / sample-only | -1.5 % | 39.4 % | no different | -0.9 % | -0.0 % |
| W5 | 12 | sample / off-O0 | -8.1 % | 32.4 % | no different | -5.8 % | -2.4 % |
| W5 | 12 | count / off-O0 | -5.9 % | 32.4 % | no different | -5.0 % | -1.6 % |
| W5 | 12 | sample / off-O2 | +4.2 % | 19.2 % | no different | -1.6 % | -1.4 % |
| W5 | 12 | count / off-O2 | +6.7 % | 26.6 % | no different | -0.7 % | -0.5 % |
| W5 | 12 | count-loops / sample | +1.6 % | 19.2 % | no different | -0.2 % | +0.4 % |
| W5 | 12 | count-loops / count | -0.8 % | 26.6 % | no different | -1.0 % | -0.5 % |
| W5 | 12 | count-loops-only / off-O0 | -0.7 % | 32.4 % | no different | +0.0 % | -0.1 % |
| W5 | 12 | count-loops-only / count-only | +2.3 % | 39.4 % | no different | +1.6 % | +1.0 % |
| W6a | 12 | count / sample | +53.9 % | 1.0 % | worse | +53.9 % | +52.8 % |
| W6a | 12 | sample-only / off-O0 | +1.2 % | 1.0 % | worse | +1.2 % | +1.0 % |
| W6a | 12 | count-only / off-O0 | +0.7 % | 1.0 % | no different | +0.7 % | +0.6 % |
| W6a | 12 | count-only / sample-only | -0.5 % | 1.0 % | no different | -0.5 % | -0.5 % |
| W6a | 12 | sample / off-O0 | -34.7 % | 1.0 % | better | -34.7 % | -34.1 % |
| W6a | 12 | count / off-O0 | +0.6 % | 1.0 % | no different | +0.6 % | +0.7 % |
| W6a | 12 | sample / off-O2 | +7.1 % | 1.0 % | worse | +7.1 % | +3.4 % |
| W6a | 12 | count / off-O2 | +64.8 % | 1.0 % | worse | +64.8 % | +58.0 % |
| W6a | 12 | count-loops / sample | -0.9 % | 1.4 % | no different | -0.9 % | -1.2 % |
| W6a | 12 | count-loops / count | -35.6 % | 1.4 % | better | -35.6 % | -35.4 % |
| W6a | 12 | count-loops-only / off-O0 | +0.0 % | 1.0 % | no different | +0.0 % | -0.1 % |
| W6a | 12 | count-loops-only / count-only | -0.7 % | 1.0 % | no different | -0.7 % | -0.7 % |
| W6b | 12 | count / sample | +13.2 % | 11.9 % | worse | +13.2 % | +10.9 % |
| W6b | 12 | sample-only / off-O0 | +0.0 % | 11.9 % | no different | +0.0 % | -0.5 % |
| W6b | 12 | count-only / off-O0 | +13.2 % | 11.4 % | worse | +13.2 % | +11.7 % |
| W6b | 12 | count-only / sample-only | +13.2 % | 11.9 % | worse | +13.2 % | +12.2 % |
| W6b | 12 | sample / off-O0 | +0.3 % | 11.9 % | no different | +0.3 % | +0.7 % |
| W6b | 12 | count / off-O0 | +13.5 % | 11.4 % | worse | +13.5 % | +11.7 % |
| W6b | 12 | sample / off-O2 | +61.3 % | 11.9 % | worse | +61.3 % | +24.1 % |
| W6b | 12 | count / off-O2 | +82.6 % | 8.1 % | worse | +82.6 % | +37.6 % |
| W6b | 12 | count-loops / sample | +31.3 % | 11.9 % | worse | +31.3 % | +27.0 % |
| W6b | 12 | count-loops / count | +16.0 % | 8.1 % | worse | +16.0 % | +14.5 % |
| W6b | 12 | count-loops-only / off-O0 | +28.6 % | 11.4 % | worse | +28.6 % | +24.8 % |
| W6b | 12 | count-loops-only / count-only | +13.6 % | 6.7 % | worse | +13.6 % | +11.8 % |
| W6c | 12 | count / sample | +6.5 % | 87.1 % | no different | +2.8 % | -2.9 % |
| W6c | 12 | sample-only / off-O0 | -2.9 % | 12.1 % | no different | +0.5 % | -1.6 % |
| W6c | 12 | count-only / off-O0 | +0.0 % | 17.6 % | no different | +0.0 % | -2.0 % |
| W6c | 12 | count-only / sample-only | +3.0 % | 17.6 % | no different | -0.5 % | -0.4 % |
| W6c | 12 | sample / off-O0 | -8.8 % | 87.1 % | no different | -3.2 % | +1.5 % |
| W6c | 12 | count / off-O0 | -2.9 % | 12.1 % | no different | -0.5 % | -1.5 % |
| W6c | 12 | sample / off-O2 | +59.0 % | 87.1 % | no different | -13.8 % | -10.5 % |
| W6c | 12 | count / off-O2 | +69.2 % | 15.4 % | worse | -11.4 % | -13.1 % |
| W6c | 12 | count-loops / sample | -29.0 % | 113.6 % | no different | +1.1 % | -0.1 % |
| W6c | 12 | count-loops / count | -33.3 % | 113.6 % | no different | -1.6 % | +2.8 % |
| W6c | 12 | count-loops-only / off-O0 | -2.9 % | 3.0 % | no different | +1.1 % | -1.3 % |
| W6c | 12 | count-loops-only / count-only | -2.9 % | 17.6 % | no different | +1.1 % | +0.7 % |
| W6d | 12 | count / sample | +54.6 % | 28.9 % | worse | +8.2 % | -0.2 % |
| W6d | 12 | sample-only / off-O0 | +2.6 % | 10.3 % | no different | +2.0 % | +0.1 % |
| W6d | 12 | count-only / off-O0 | +5.1 % | 12.2 % | no different | +3.2 % | +0.2 % |
| W6d | 12 | count-only / sample-only | +2.5 % | 12.2 % | no different | +1.2 % | +0.1 % |
| W6d | 12 | sample / off-O0 | -37.8 % | 28.9 % | better | -6.9 % | +3.8 % |
| W6d | 12 | count / off-O0 | -3.8 % | 10.3 % | no different | +0.8 % | +3.6 % |
| W6d | 12 | sample / off-O2 | +6.6 % | 28.9 % | no different | -12.5 % | -8.1 % |
| W6d | 12 | count / off-O2 | +64.8 % | 22.0 % | worse | -5.3 % | -8.3 % |
| W6d | 12 | count-loops / sample | -8.2 % | 28.9 % | no different | -3.0 % | +0.1 % |
| W6d | 12 | count-loops / count | -40.7 % | 6.7 % | better | -10.4 % | +0.3 % |
| W6d | 12 | count-loops-only / off-O0 | +11.5 % | 10.3 % | worse | +4.4 % | +0.7 % |
| W6d | 12 | count-loops-only / count-only | +6.1 % | 12.2 % | no different | +1.2 % | +0.4 % |

Entry counts miss long calls: **yes**

## Wrong picks and misses

| workload | row | from | oracle | picks | oracle size | hits | precision | recall | recall by hot time | wasted tier work |
|---|---|---|---|---|---|---|---|---|---|---|
| W1 | sample | tiered run p1 | step 00 hot list | 845 | 781 | 637 | 0.754 | 0.816 | 0.971 | 0.203 |
| W1 | count | tiered run p1 | step 00 hot list | 2094 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.459 |
| W1 | count-eq | tiered run p1 | step 00 hot list | 2095 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.462 |
| W1 | count-loops | tiered run p1 | step 00 hot list | 2388 | 781 | 770 | 0.322 | 0.986 | 0.998 | 0.556 |
| W1 | sample | offline, sample-only p1 | step 00 hot list | 840 | 781 | 644 | 0.767 | 0.825 | 0.973 | - |
| W1 | count | offline, count-only p1, N=102400 | step 00 hot list | 2203 | 781 | 737 | 0.335 | 0.944 | 0.990 | - |
| W1 | count-loops | offline, count-loops-only p1, N=102400 | step 00 hot list | 2552 | 781 | 770 | 0.302 | 0.986 | 0.998 | - |
| W2 | sample | tiered run p1 | step 00 hot list | 959 | 864 | 701 | 0.731 | 0.811 | 0.970 | 0.160 |
| W2 | count | tiered run p1 | step 00 hot list | 2922 | 864 | 802 | 0.274 | 0.928 | 0.986 | 0.472 |
| W2 | sample | offline, sample-only p1 | step 00 hot list | 975 | 864 | 707 | 0.725 | 0.818 | 0.971 | - |
| W2 | count | offline, count-only p1, N=102400 | step 00 hot list | 3067 | 864 | 804 | 0.262 | 0.931 | 0.986 | - |
| W3 | sample | tiered run p1 | sample-only reference | 5 | 0 | 0 | 0.000 | - | - | 1.000 |
| W3 | count | tiered run p1 | sample-only reference | 26 | 0 | 0 | 0.000 | - | - | 1.000 |
| W3 | sample | offline, sample-only p1 | sample-only reference | 4 | 0 | 0 | 0.000 | - | - | - |
| W3 | count | offline, count-only p1, N=102400 | sample-only reference | 26 | 0 | 0 | 0.000 | - | - | - |
| W4 | sample | tiered run p1 | sample-only reference | 108 | 121 | 103 | 0.954 | 0.851 | 0.989 | 0.020 |
| W4 | count | tiered run p1 | sample-only reference | 140 | 121 | 81 | 0.579 | 0.669 | 0.893 | 0.317 |
| W4 | count-loops | tiered run p1 | sample-only reference | 193 | 121 | 121 | 0.627 | 1.000 | 1.000 | 0.285 |
| W4 | sample | offline, sample-only p1 | sample-only reference | 123 | 121 | 115 | 0.935 | 0.950 | 0.998 | - |
| W4 | count | offline, count-only p1, N=102400 | sample-only reference | 141 | 121 | 81 | 0.574 | 0.669 | 0.893 | - |
| W4 | count-loops | offline, count-loops-only p1, N=102400 | sample-only reference | 195 | 121 | 121 | 0.621 | 1.000 | 1.000 | - |
| W5 | sample | tiered run p1 | sample-only reference | 8 | 10 | 8 | 1.000 | 0.800 | 0.811 | 0.000 |
| W5 | count | tiered run p1 | sample-only reference | 9 | 10 | 6 | 0.667 | 0.600 | 0.755 | 0.094 |
| W5 | count-loops | tiered run p1 | sample-only reference | 13 | 10 | 10 | 0.769 | 1.000 | 1.000 | 0.038 |
| W5 | sample | offline, sample-only p1 | sample-only reference | 10 | 10 | 10 | 1.000 | 1.000 | 1.000 | - |
| W5 | count | offline, count-only p1, N=102400 | sample-only reference | 9 | 10 | 6 | 0.667 | 0.600 | 0.755 | - |
| W5 | count-loops | offline, count-loops-only p1, N=102400 | sample-only reference | 13 | 10 | 10 | 0.769 | 1.000 | 1.000 | - |
| W6a | sample | tiered run p1 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | 0.000 |
| W6a | count | tiered run p1 | sample-only reference | 0 | 1 | 0 | - | 0.000 | 0.000 | - |
| W6a | count-loops | tiered run p1 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | 0.000 |
| W6a | sample | offline, sample-only p1 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | - |
| W6a | count | offline, count-only p1, N=102400 | sample-only reference | 0 | 1 | 0 | - | 0.000 | 0.000 | - |
| W6a | count-loops | offline, count-loops-only p1, N=102400 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | - |
| W6b | sample | tiered run p1 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | 0.000 |
| W6b | count | tiered run p1 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | 0.000 |
| W6b | count-loops | tiered run p1 | sample-only reference | 2 | 1 | 1 | 0.500 | 1.000 | 1.000 | 0.737 |
| W6b | sample | offline, sample-only p1 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | - |
| W6b | count | offline, count-only p1, N=102400 | sample-only reference | 1 | 1 | 1 | 1.000 | 1.000 | 1.000 | - |
| W6b | count-loops | offline, count-loops-only p1, N=102400 | sample-only reference | 2 | 1 | 1 | 0.500 | 1.000 | 1.000 | - |
| W6c | sample | tiered run p1 | sample-only reference | 2 | 2 | 2 | 1.000 | 1.000 | 1.000 | 0.000 |
| W6c | count | tiered run p1 | sample-only reference | 0 | 2 | 0 | - | 0.000 | 0.000 | - |
| W6c | count-loops | tiered run p1 | sample-only reference | 2 | 2 | 2 | 1.000 | 1.000 | 1.000 | 0.000 |
| W6c | sample | offline, sample-only p1 | sample-only reference | 2 | 2 | 2 | 1.000 | 1.000 | 1.000 | - |
| W6c | count | offline, count-only p1, N=102400 | sample-only reference | 0 | 2 | 0 | - | 0.000 | 0.000 | - |
| W6c | count-loops | offline, count-loops-only p1, N=102400 | sample-only reference | 2 | 2 | 2 | 1.000 | 1.000 | 1.000 | - |
| W6d | sample | tiered run p1 | sample-only reference | 9 | 11 | 9 | 1.000 | 0.818 | 0.933 | 0.000 |
| W6d | count | tiered run p1 | sample-only reference | 12 | 11 | 5 | 0.417 | 0.455 | 0.383 | 0.436 |
| W6d | count-loops | tiered run p1 | sample-only reference | 18 | 11 | 11 | 0.611 | 1.000 | 1.000 | 0.138 |
| W6d | sample | offline, sample-only p1 | sample-only reference | 11 | 11 | 10 | 0.909 | 0.909 | 0.981 | - |
| W6d | count | offline, count-only p1, N=102400 | sample-only reference | 12 | 11 | 5 | 0.417 | 0.455 | 0.383 | - |
| W6d | count-loops | offline, count-loops-only p1, N=102400 | sample-only reference | 18 | 11 | 11 | 0.611 | 1.000 | 1.000 | - |

## Offline sweep of counting's threshold (from the count-only row of pass 1)

| workload | 50 | 100 | 200 | 400 | 800 | 1600 | 3200 | 6400 | 12800 | 25600 | 51200 | 102400 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| W1 (picks / precision / recall / weighted recall) | 14321 / 0.05 / 1.00 / 1.00 | 13597 / 0.06 / 1.00 / 1.00 | 12929 / 0.06 / 1.00 / 1.00 | 11660 / 0.07 / 1.00 / 1.00 | 10521 / 0.07 / 1.00 / 1.00 | 9382 / 0.08 / 1.00 / 1.00 | 8030 / 0.10 / 1.00 / 1.00 | 6563 / 0.12 / 1.00 / 1.00 | 5111 / 0.15 / 1.00 / 1.00 | 4014 / 0.19 / 0.99 / 1.00 | 3045 / 0.25 / 0.97 / 0.99 | 2203 / 0.33 / 0.94 / 0.99 |
| W2 (picks / precision / recall / weighted recall) | 18968 / 0.05 / 1.00 / 1.00 | 18043 / 0.05 / 1.00 / 1.00 | 17274 / 0.05 / 1.00 / 1.00 | 15647 / 0.05 / 0.99 / 1.00 | 14272 / 0.06 / 0.99 / 1.00 | 12749 / 0.07 / 0.99 / 1.00 | 11003 / 0.08 / 0.99 / 1.00 | 9085 / 0.09 / 0.99 / 1.00 | 7069 / 0.12 / 0.99 / 1.00 | 5518 / 0.15 / 0.99 / 1.00 | 4244 / 0.20 / 0.97 / 0.99 | 3067 / 0.26 / 0.93 / 0.99 |
| W3 (picks / precision / recall / weighted recall) | 3165 / 0.00 / - / - | 2421 / 0.00 / - / - | 1764 / 0.00 / - / - | 1388 / 0.00 / - / - | 1026 / 0.00 / - / - | 714 / 0.00 / - / - | 418 / 0.00 / - / - | 247 / 0.00 / - / - | 173 / 0.00 / - / - | 102 / 0.00 / - / - | 55 / 0.00 / - / - | 26 / 0.00 / - / - |
| W4 (picks / precision / recall / weighted recall) | 214 / 0.40 / 0.71 / 0.92 | 206 / 0.41 / 0.70 / 0.92 | 200 / 0.41 / 0.69 / 0.92 | 172 / 0.48 / 0.69 / 0.92 | 171 / 0.49 / 0.69 / 0.92 | 162 / 0.51 / 0.69 / 0.92 | 149 / 0.56 / 0.69 / 0.92 | 149 / 0.56 / 0.69 / 0.92 | 147 / 0.56 / 0.68 / 0.90 | 144 / 0.57 / 0.68 / 0.90 | 141 / 0.57 / 0.67 / 0.89 | 141 / 0.57 / 0.67 / 0.89 |
| W5 (picks / precision / recall / weighted recall) | 29 / 0.34 / 1.00 / 1.00 | 29 / 0.34 / 1.00 / 1.00 | 29 / 0.34 / 1.00 / 1.00 | 15 / 0.60 / 0.90 / 0.95 | 12 / 0.75 / 0.90 / 0.95 | 10 / 0.70 / 0.70 / 0.86 | 9 / 0.67 / 0.60 / 0.76 | 9 / 0.67 / 0.60 / 0.76 | 9 / 0.67 / 0.60 / 0.76 | 9 / 0.67 / 0.60 / 0.76 | 9 / 0.67 / 0.60 / 0.76 | 9 / 0.67 / 0.60 / 0.76 |
| W6a (picks / precision / recall / weighted recall) | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 |
| W6b (picks / precision / recall / weighted recall) | 602 / 0.00 / 1.00 / 1.00 | 602 / 0.00 / 1.00 / 1.00 | 602 / 0.00 / 1.00 / 1.00 | 602 / 0.00 / 1.00 / 1.00 | 602 / 0.00 / 1.00 / 1.00 | 602 / 0.00 / 1.00 / 1.00 | 1 / 1.00 / 1.00 / 1.00 | 1 / 1.00 / 1.00 / 1.00 | 1 / 1.00 / 1.00 / 1.00 | 1 / 1.00 / 1.00 / 1.00 | 1 / 1.00 / 1.00 / 1.00 | 1 / 1.00 / 1.00 / 1.00 |
| W6c (picks / precision / recall / weighted recall) | 1 / 0.00 / 0.00 / 0.00 | 1 / 0.00 / 0.00 / 0.00 | 1 / 0.00 / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 | 0 / - / 0.00 / 0.00 |
| W6d (picks / precision / recall / weighted recall) | 13 / 0.38 / 0.45 / 0.38 | 13 / 0.38 / 0.45 / 0.38 | 13 / 0.38 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 | 12 / 0.42 / 0.45 / 0.38 |

## Detection lag (seconds; median over the passes of each quantile)

| workload | row | verdict lag p50 | p90 | max | tier-1 lag p50 | p90 | max | publish latency p50 | units before main | last publish s |
|---|---|---|---|---|---|---|---|---|---|---|
| W1 | sample | 6.654 | 34.278 | 86.786 | 6.698 | 34.285 | 86.791 | 0.013 | 0 | 90.01 |
| W1 | count | 3.665 | 22.180 | 80.257 | 3.703 | 22.200 | 80.270 | 0.015 | 0 | 88.36 |
| W1 | count-eq | 3.656 | 22.501 | 80.179 | 3.684 | 22.512 | 80.188 | 0.015 | 0 | 88.43 |
| W1 | count-loops | 2.857 | 20.315 | 78.901 | 2.895 | 20.331 | 78.911 | 0.019 | 0 | 86.92 |
| W2 | sample | 9.352 | 48.938 | 112.653 | 9.357 | 48.946 | 112.656 | 0.012 | 0 | 117.09 |
| W2 | count | 5.145 | 31.243 | 103.763 | 5.168 | 31.247 | 103.769 | 0.011 | 0 | 116.34 |
| W3 | sample | 1.069 | 4.329 | 4.329 | 2.086 | 5.341 | 5.341 | 0.061 | 0 | 11.04 |
| W3 | count | 3.917 | 3.956 | 4.671 | 3.936 | 3.964 | 4.688 | 0.013 | 0 | 6.34 |
| W5 | sample | 1.839 | 8.842 | 8.842 | 1.884 | 8.845 | 8.845 | 0.015 | 0 | 9.01 |
| W5 | count | 0.158 | 0.365 | 0.365 | 0.287 | 0.369 | 0.369 | 0.108 | 0 | 0.54 |
| W5 | count-loops | 0.156 | 0.365 | 0.366 | 0.252 | 0.368 | 0.370 | 0.101 | 0 | 0.53 |
| W6a | sample | 0.015 | 0.015 | 0.015 | 0.021 | 0.021 | 0.021 | 0.008 | 0 | 0.06 |
| W6a | count-loops | 0.007 | 0.007 | 0.007 | 0.016 | 0.016 | 0.016 | 0.009 | 0 | 0.05 |
| W6b | sample | 0.017 | 0.017 | 0.017 | 0.026 | 0.026 | 0.026 | 0.011 | 0 | 0.07 |
| W6b | count | 0.005 | 0.005 | 0.005 | 0.016 | 0.016 | 0.016 | 0.010 | 0 | 0.06 |
| W6b | count-loops | 0.003 | 0.003 | 0.003 | 0.012 | 0.012 | 0.012 | 0.012 | 0 | 0.06 |
| W6c | sample | 0.065 | 0.065 | 0.065 | 0.283 | 0.283 | 0.283 | 0.266 | 0 | 0.44 |
| W6c | count-loops | 0.053 | 0.053 | 0.053 | 0.238 | 0.238 | 0.238 | 0.232 | 0 | 0.41 |
| W6d | sample | 0.194 | 0.568 | 0.568 | 0.280 | 0.583 | 0.583 | 0.070 | 0 | 0.97 |
| W6d | count | 0.009 | 0.487 | 0.493 | 0.192 | 0.490 | 0.498 | 0.073 | 0 | 0.92 |
| W6d | count-loops | 0.009 | 0.354 | 0.361 | 0.233 | 0.358 | 0.367 | 0.165 | 0 | 0.79 |

## Code size (objects.csv of pass 1: objects, code bytes, data bytes by kind)

| workload | row | kinds |
|---|---|---|
| W1 | off-O0 | data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18013 objects, 42936793 code, 17665420 data |
| W1 | off-O2 | data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 14487 objects, 14756081 code, 16893371 data |
| W1 | sample | data: 30 objects, 0 code, 2162091 data; hot: 816 objects, 1501243 code, 1626866 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18007 objects, 42936340 code, 17665060 data |
| W1 | count | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; hot: 2094 objects, 2273265 code, 2601775 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18006 objects, 43327300 code, 17665176 data |
| W1 | sample-only | data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18013 objects, 42936793 code, 17665420 data |
| W1 | count-only | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18013 objects, 43328694 code, 17665596 data |
| W1 | count-eq | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; hot: 2095 objects, 2273394 code, 2601879 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18006 objects, 43327300 code, 17665176 data |
| W1 | count-loops | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; hot: 2388 objects, 2983946 code, 3360664 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18005 objects, 43508699 code, 17666292 data |
| W1 | count-loops-only | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 18013 objects, 43510133 code, 17666764 data |
| W2 | off-O0 | data: 30 objects, 0 code, 2149740 data; stub: 1 objects, 1988256 code, 662816 data; unit: 23469 objects, 39391011 code, 17933680 data |
| W2 | off-O2 | data: 30 objects, 0 code, 2149740 data; stub: 1 objects, 1988256 code, 662816 data; unit: 16619 objects, 14400543 code, 16397788 data |
| W2 | sample | data: 30 objects, 0 code, 2149740 data; hot: 933 objects, 1606801 code, 1624789 data; stub: 1 objects, 1988256 code, 662816 data; unit: 23468 objects, 39390946 code, 17933620 data |
| W2 | count | counters: 1 objects, 0 code, 622592 data; data: 30 objects, 0 code, 2149740 data; hot: 2922 objects, 2404910 code, 2640315 data; stub: 1 objects, 1988256 code, 662816 data; unit: 23468 objects, 39863648 code, 17934172 data |
| W2 | sample-only | data: 30 objects, 0 code, 2149740 data; stub: 1 objects, 1988256 code, 662816 data; unit: 23469 objects, 39391011 code, 17933680 data |
| W2 | count-only | counters: 1 objects, 0 code, 622592 data; data: 30 objects, 0 code, 2149740 data; stub: 1 objects, 1988256 code, 662816 data; unit: 23469 objects, 39863671 code, 17934224 data |
| W3 | off-O0 | data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 11172 objects, 30098705 code, 12330348 data |
| W3 | off-O2 | data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 9167 objects, 10273378 code, 11840944 data |
| W3 | sample | data: 30 objects, 0 code, 2162091 data; hot: 5 objects, 4615 code, 4304 data; stub: 1 objects, 1966688 code, 655624 data; unit: 11172 objects, 30098705 code, 12330348 data |
| W3 | count | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; hot: 26 objects, 19201 code, 24260 data; stub: 1 objects, 1966688 code, 655624 data; unit: 11172 objects, 30355332 code, 12330452 data |
| W3 | sample-only | data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 11172 objects, 30098705 code, 12330348 data |
| W3 | count-only | counters: 1 objects, 0 code, 602112 data; data: 30 objects, 0 code, 2162091 data; stub: 1 objects, 1966688 code, 655624 data; unit: 11172 objects, 30355332 code, 12330452 data |
| W5 | off-O0 | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 510895 code, 230848 data |
| W5 | off-O2 | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 86 objects, 177594 code, 223808 data |
| W5 | sample | data: 3 objects, 0 code, 182454 data; hot: 8 objects, 15802 code, 17036 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 510895 code, 230848 data |
| W5 | count | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; hot: 9 objects, 4878 code, 7896 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 513984 code, 230848 data |
| W5 | sample-only | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 510895 code, 230848 data |
| W5 | count-only | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 513984 code, 230848 data |
| W5 | count-loops | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; hot: 13 objects, 16232 code, 17248 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 515990 code, 230856 data |
| W5 | count-loops-only | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 110 objects, 515990 code, 230856 data |
| W6a | off-O0 | data: 1 objects, 0 code, 4893 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 98511 code, 31124 data |
| W6a | off-O2 | data: 1 objects, 0 code, 4893 data; stub: 1 objects, 2432 code, 872 data; unit: 30 objects, 33135 code, 30360 data |
| W6a | sample | data: 1 objects, 0 code, 4893 data; hot: 1 objects, 273 code, 0 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 98511 code, 31124 data |
| W6a | count | counters: 1 objects, 0 code, 4096 data; data: 1 objects, 0 code, 4893 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 99578 code, 31124 data |
| W6a | sample-only | data: 1 objects, 0 code, 4893 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 98511 code, 31124 data |
| W6a | count-only | counters: 1 objects, 0 code, 4096 data; data: 1 objects, 0 code, 4893 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 99578 code, 31124 data |
| W6a | count-loops | counters: 1 objects, 0 code, 4096 data; data: 1 objects, 0 code, 4893 data; hot: 1 objects, 273 code, 0 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 100176 code, 31124 data |
| W6a | count-loops-only | counters: 1 objects, 0 code, 4096 data; data: 1 objects, 0 code, 4893 data; stub: 1 objects, 2432 code, 872 data; unit: 39 objects, 100176 code, 31124 data |
| W6b | off-O0 | data: 1 objects, 0 code, 16934 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 228695 code, 124336 data |
| W6b | off-O2 | data: 1 objects, 0 code, 16934 data; stub: 1 objects, 23984 code, 8056 data; unit: 328 objects, 87811 code, 92824 data |
| W6b | sample | data: 1 objects, 0 code, 16934 data; hot: 1 objects, 70 code, 0 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 228695 code, 124336 data |
| W6b | count | counters: 1 objects, 0 code, 8192 data; data: 1 objects, 0 code, 16934 data; hot: 1 objects, 70 code, 0 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 240527 code, 124336 data |
| W6b | sample-only | data: 1 objects, 0 code, 16934 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 228695 code, 124336 data |
| W6b | count-only | counters: 1 objects, 0 code, 8192 data; data: 1 objects, 0 code, 16934 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 240527 code, 124336 data |
| W6b | count-loops | counters: 1 objects, 0 code, 8192 data; data: 1 objects, 0 code, 16934 data; hot: 1 objects, 70 code, 0 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 241143 code, 124336 data |
| W6b | count-loops-only | counters: 1 objects, 0 code, 8192 data; data: 1 objects, 0 code, 16934 data; stub: 1 objects, 23984 code, 8056 data; unit: 636 objects, 241143 code, 124336 data |
| W6c | off-O0 | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 484508 code, 217596 data |
| W6c | off-O2 | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 77 objects, 167481 code, 210536 data |
| W6c | sample | data: 3 objects, 0 code, 182454 data; hot: 2 objects, 5128 code, 3568 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 484508 code, 217596 data |
| W6c | count | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 487281 code, 217596 data |
| W6c | sample-only | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 484508 code, 217596 data |
| W6c | count-only | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 487281 code, 217596 data |
| W6c | count-loops | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; hot: 2 objects, 5128 code, 3568 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 489125 code, 217604 data |
| W6c | count-loops-only | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 97 objects, 489125 code, 217604 data |
| W6d | off-O0 | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 539829 code, 231564 data |
| W6d | off-O2 | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 91 objects, 186517 code, 228348 data |
| W6d | sample | data: 3 objects, 0 code, 182454 data; hot: 9 objects, 18876 code, 15064 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 539829 code, 231564 data |
| W6d | count | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; hot: 12 objects, 7029 code, 9376 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 543023 code, 231564 data |
| W6d | sample-only | data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 539829 code, 231564 data |
| W6d | count-only | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 543023 code, 231564 data |
| W6d | count-loops | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; hot: 18 objects, 22911 code, 20096 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 545626 code, 231572 data |
| W6d | count-loops-only | counters: 1 objects, 0 code, 53248 data; data: 3 objects, 0 code, 182454 data; stub: 1 objects, 195104 code, 65096 data; unit: 115 objects, 545626 code, 231572 data |

## Other rows (single runs: sweep, calibration, controls; not decision-grade)

| workload | row | label | cpus | figure | wall s | user+sys s | peak RSS MiB | picked | tiered | tier lowering s | first publish s | load | setting |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| B:binary-trees | sample-only | cal | 12 | 191 | 2.61 | 8.23 | 596 | 0 | 0 | 0 | - | 1.40 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:binary-trees | count-only | cal | 12 | 199 | 2.69 | 8.42 | 606 | 0 | 0 | 0 | - | 1.44 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:list-fold | sample-only | cal | 12 | 68 | 1.89 | 7.52 | 756 | 0 | 0 | 0 | - | 1.44 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:list-fold | count-only | cal | 12 | 70 | 1.91 | 7.51 | 762 | 0 | 0 | 0 | - | 1.41 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:dict | sample-only | cal | 12 | 277 | 3.24 | 9.65 | 718 | 0 | 0 | 0 | - | 1.41 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:dict | count-only | cal | 12 | 272 | 3.18 | 9.65 | 718 | 0 | 0 | 0 | - | 1.38 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:merkletrees | sample-only | cal | 12 | 251 | 3.05 | 9.35 | 793 | 0 | 0 | 0 | - | 1.38 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:merkletrees | count-only | cal | 12 | 261 | 3.06 | 9.38 | 797 | 0 | 0 | 0 | - | 1.40 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:hashed-spine | sample-only | cal | 12 | 107 | 2.13 | 7.93 | 661 | 0 | 0 | 0 | - | 1.36 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:hashed-spine | count-only | cal | 12 | 116 | 2.16 | 7.92 | 687 | 0 | 0 | 0 | - | 1.36 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:kernel-callbacks | sample-only | cal | 12 | 160 | 2.50 | 8.90 | 854 | 0 | 0 | 0 | - | 1.33 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:kernel-callbacks | count-only | cal | 12 | 160 | 2.54 | 8.89 | 867 | 0 | 0 | 0 | - | 1.33 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:cb-list-filter-pap | sample-only | cal | 12 | 224 | 2.89 | 8.57 | 603 | 0 | 0 | 0 | - | 1.39 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:cb-list-filter-pap | count-only | cal | 12 | 224 | 2.87 | 8.64 | 613 | 0 | 0 | 0 | - | 1.39 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:dc-list-mapn | sample-only | cal | 12 | 175 | 2.62 | 8.78 | 753 | 0 | 0 | 0 | - | 1.31 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:dc-list-mapn | count-only | cal | 12 | 179 | 2.73 | 9.16 | 762 | 0 | 0 | 0 | - | 1.31 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:fib | sample-only | cal | 12 | 323 | 3.43 | 9.09 | 419 | 0 | 0 | 0 | - | 1.28 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:fib | count-only | cal | 12 | 339 | 3.53 | 9.10 | 415 | 0 | 0 | 0 | - | 1.26 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:mandelbrot | sample-only | cal | 12 | 1317 | 9.42 | 15.25 | 414 | 0 | 0 | 0 | - | 1.24 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:mandelbrot | count-only | cal | 12 | 1318 | 9.44 | 15.30 | 417 | 0 | 0 | 0 | - | 1.22 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:matmul | sample-only | cal | 12 | 936 | 7.13 | 12.98 | 636 | 0 | 0 | 0 | - | 1.18 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:matmul | count-only | cal | 12 | 925 | 7.05 | 12.76 | 637 | 0 | 0 | 0 | - | 1.35 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:string-append | sample-only | cal | 12 | 125 | 2.27 | 8.34 | 815 | 0 | 0 | 0 | - | 1.33 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:string-append | count-only | cal | 12 | 130 | 2.30 | 8.38 | 820 | 0 | 0 | 0 | - | 1.30 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:json | sample-only | cal | 12 | 70 | 1.91 | 7.88 | 655 | 0 | 0 | 0 | - | 1.30 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:json | count-only | cal | 12 | 68 | 1.90 | 7.92 | 675 | 0 | 0 | 0 | - | 1.28 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:word-freq | sample-only | cal | 12 | 183 | 2.64 | 8.88 | 694 | 0 | 0 | 0 | - | 1.28 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:word-freq | count-only | cal | 12 | 190 | 2.68 | 8.93 | 716 | 0 | 0 | 0 | - | 1.25 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| B:seqdict-int | sample-only | cal | 12 | 114 | 2.28 | 8.86 | 760 | 0 | 0 | 0 | - | 1.25 | ECO_RUN_TIER_HOT_MS=3600000 |
| B:seqdict-int | count-only | cal | 12 | 113 | 2.32 | 8.93 | 761 | 0 | 0 | 0 | - | 1.23 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| W5 | sample-only | cal | 12 | 70 | 18.75 | 39.59 | 700 | 0 | 0 | 0 | - | 1.23 | ECO_RUN_TIER_HOT_MS=3600000 |
| W5 | count-only | cal | 12 | 67 | 18.69 | 39.06 | 666 | 0 | 0 | 0 | - | 1.47 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| W3 | sample-only | cal | 12 | 29.94 | 29.94 | 102.89 | 3378 | 0 | 0 | 0 | - | 1.34 | ECO_RUN_TIER_HOT_MS=3600000 |
| W3 | count-only | cal | 12 | 30.27 | 30.27 | 104.09 | 3461 | 0 | 0 | 0 | - | 1.45 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904 |
| W5 | sample | rep1 | 12 | 59.50 | 17.73 | 38.52 | 686 | 9 | 9 | 0.17 | 0.64 | 1.39 |  |
| W5 | count | rep1 | 12 | 66 | 17.81 | 38.39 | 691 | 9 | 9 | 0.06 | 0.44 | 1.41 | ECO_RUN_TIER_TEST_DETECT=count |
| W5 | sample | rep2 | 12 | 60.50 | 17.61 | 37.89 | 705 | 8 | 8 | 0.17 | 0.53 | 1.30 |  |
| W5 | count | rep2 | 12 | 63.50 | 17.97 | 38.77 | 692 | 9 | 9 | 0.07 | 0.42 | 1.23 | ECO_RUN_TIER_TEST_DETECT=count |
| W5 | sample | rep3 | 12 | 62 | 17.37 | 38.02 | 708 | 7 | 7 | 0.17 | 0.59 | 1.42 |  |
| W5 | count | rep3 | 12 | 59 | 17.51 | 37.72 | 682 | 9 | 9 | 0.07 | 0.44 | 1.33 | ECO_RUN_TIER_TEST_DETECT=count |
| W1 | count | sweepN100 | 12 | 112.18 | 112.18 | 359.97 | 10311 | 13518 | 13518 | 110.33 | 1.63 | 1.33 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=100 |
| W1 | count | sweepN1000 | 12 | 109.18 | 109.18 | 331.43 | 10354 | 10005 | 10005 | 87.58 | 2.21 | 1.47 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=1000 |
| W1 | count | sweepN10000 | 12 | 106.14 | 106.14 | 290.24 | 10321 | 5410 | 5410 | 55.29 | 2.70 | 1.40 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=10000 |
| W1 | count | sweepN100000 | 12 | 106.75 | 106.75 | 258.03 | 10407 | 2111 | 2111 | 25.25 | 4.21 | 1.37 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=100000 |
| W1 | sample | sweepT1 | 12 | 104.89 | 104.89 | 262.88 | 10376 | 2164 | 2126 | 33.82 | 2.96 | 1.28 | ECO_RUN_TIER_HOT_MS=1 |
| W1 | sample | sweepT10 | 12 | 107.84 | 107.84 | 246.26 | 10310 | 851 | 828 | 16.14 | 2.66 | 1.48 | ECO_RUN_TIER_HOT_MS=10 |
| W1 | sample | sweepT100 | 12 | 119.72 | 119.72 | 244.13 | 10238 | 148 | 142 | 2.84 | 7.41 | 1.35 | ECO_RUN_TIER_HOT_MS=100 |
| W3 | count | sweepN100 | 12 | 32.51 | 32.51 | 135.95 | 3457 | 2409 | 2262 | 23.20 | 1.60 | 1.35 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=100 |
| W3 | count | sweepN1000 | 12 | 31.46 | 31.46 | 118.58 | 3466 | 895 | 895 | 9.88 | 2.21 | 1.39 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=1000 |
| W3 | count | sweepN10000 | 12 | 30.94 | 30.94 | 109.57 | 3442 | 191 | 190 | 2.52 | 2.96 | 1.38 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=10000 |
| W3 | count | sweepN100000 | 12 | 30.95 | 30.95 | 107.09 | 3467 | 26 | 26 | 0.24 | 4.22 | 1.38 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=100000 |
| W3 | sample | sweepT1 | 12 | 31.20 | 31.20 | 108.33 | 3410 | 60 | 56 | 1.05 | 2.63 | 1.29 | ECO_RUN_TIER_HOT_MS=1 |
| W3 | sample | sweepT10 | 12 | 30.31 | 30.31 | 105.87 | 3385 | 9 | 9 | 0.23 | 4.26 | 1.49 | ECO_RUN_TIER_HOT_MS=10 |
| W3 | sample | sweepT100 | 12 | 30.07 | 30.07 | 103.36 | 3384 | 0 | 0 | 0 | - | 1.29 | ECO_RUN_TIER_HOT_MS=100 |
| W5 | count | sweepN100 | 12 | 64.50 | 17.62 | 38.43 | 694 | 29 | 29 | 0.23 | 0.34 | 1.34 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=100 |
| W5 | count | sweepN1000 | 12 | 59 | 17.37 | 37.59 | 688 | 12 | 12 | 0.14 | 0.38 | 1.38 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=1000 |
| W5 | count | sweepN10000 | 12 | 62.50 | 17.80 | 39.08 | 709 | 9 | 9 | 0.07 | 0.39 | 1.30 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=10000 |
| W5 | count | sweepN100000 | 12 | 64 | 17.64 | 38.18 | 695 | 9 | 9 | 0.06 | 0.41 | 1.27 | ECO_RUN_TIER_TEST_DETECT=count ECO_RUN_TIER_TEST_HOT_CALLS=100000 |
| W5 | sample | sweepT1 | 12 | 61 | 17.73 | 38.23 | 692 | 11 | 11 | 0.17 | 0.39 | 1.21 | ECO_RUN_TIER_HOT_MS=1 |
| W5 | sample | sweepT10 | 12 | 60 | 17.53 | 38.18 | 682 | 9 | 9 | 0.17 | 0.74 | 1.15 | ECO_RUN_TIER_HOT_MS=10 |
| W5 | sample | sweepT100 | 12 | 63 | 18.32 | 39.18 | 684 | 4 | 4 | 0.09 | 4.51 | 1.12 | ECO_RUN_TIER_HOT_MS=100 |
| W1 | off-O2 | rb9 | 12 | 141.69 | 141.69 | 384.02 | 10314 | - | 0 | 0 | - | 1.40 |  |
| W1 | off-O0 | rb9 | 12 | 147.64 | 147.64 | 265.64 | 10299 | - | 0 | 0 | - | 1.40 |  |

## Do the picks repeat between runs (W5)

- sample: 3 runs, pick counts [9, 8, 7], in every run 7, in any run 9, identical sets: no
- count: 3 runs, pick counts [9, 9, 9], in every run 9, in any run 9, identical sets: yes

---

# Follow-up: the either detector (`both`, `both-loops`), 2026-12-19

Produced by `detect-analyse.py --root /tmp/ecorun/tier-build/step06x5b/meas arms` from 166 rows
`detect-run.py` took on 2026-12-19 after the tables above (same machine, same protocol: one
binary per comparison, `--no-cache`, unit log on, rows interleaved and rotated by two per pass,
every run behind the load gate, every output checked, none failed, none dropped). The rows are
appended to `runs.csv` with the label prefix `6x5b-`. Report:
`/tmp/ecorun/tier-build/reports/step06x5b.md`; record: the plan's "Decision record", addendum.

Arms: `sample`, `count`, `count-loops` as above; `both` = sampler + entry counters, `both-loops`
= sampler + entry and loop counters (a unit tiers when either gives it a verdict); `both-only`,
`both-loops-only` = both detectors running with thresholds out of reach (nothing tiers).

**Binaries.** The branch was rebased onto master during the session. W1 and the sweep ran on
the binary built before the rebase (`eco-run-tiertest` sha256 00683a90e1dd685a...); W2, W3,
W4, W6a, W6b on the rebuilt one (141e822319da10b5...). The check rows on the rebuilt binaries
(`rb9`, `rebase` below) are within 0.8 % of W1's medians, so the rebase did not move the
baseline. No table mixes binaries.

**Cut short by user ruling** (the user chose `count-loops` going forward): W4 has one whole pass
and part of a second (no second `off-O0`, `sample` or `both-loops-only` run). Its rows are
**not decision-grade** and the rule is not applied to them ("not read"). Everything else has 3
or 5 passes. In W1, `both-loops-only`'s fifth run read 215.91 s against 151.6 to 156.4 s for the
other four (load at start 1.43; cause unknown; kept, the median is unaffected).

The column "hot-list units only this source found" in the accuracy table: of the hot-list hits
whose verdict came from the sampler, those whose count was below the threshold when the run
ended (tier-1 code does not count, so this overstates it); of those whose verdict came from the
counters, those whose sampled CPU never reached theta in the whole run.

## W1 optimized self-compile (s wall; 5 passes)

| arm | runs | median | spread | against | d | n | reading | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0 | 151.24, 148.73, 148.61, 149.17, 150.78 | 149.17 | 1.8 % | - | - | - | - | 149.17 | 268.33 | 10257 | - | - | 0 | 0 | - | 1.47, 1.39, 1.33, 1.38, 1.47 |
| off-O2 | 142.31, 141.03, 141.84, 141.98, 143.53 | 141.98 | 1.8 % | - | - | - | - | 141.98 | 385.42 | 10330 | - | - | 0 | 0 | - | 1.35, 1.35, 1.32, 1.34, 1.49 |
| sample | 108.17, 107.63, 108.05, 107.63, 108.66 | 108.05 | 1.0 % | - | - | - | - | 108.05 | 247.01 | 10277 | 841 | - | 818 | 15.30 | 4.35 | 1.43, 1.47, 1.36, 1.44, 1.32 |
| count | 106.21, 106.04, 106.33, 105.95, 106.96 | 106.21 | 1.0 % | sample | -1.7 % | 1.9 % | no different | 106.21 | 256.46 | 10396 | 2094 | - | 2094 | 24.95 | 4.25 | 1.35, 1.43, 1.28, 1.45, 1.38 |
| count-loops | 105.04, 105.79, 105.62, 105.54, 108.56 | 105.62 | 3.3 % | sample | -2.2 % | 6.7 % | no different | 105.62 | 263.90 | 10348 | 2389 | - | 2389 | 32.53 | 4.21 | 1.30, 1.41, 1.41, 1.31, 1.47 |
| both | 107.05, 107.11, 107.20, 106.50, 107.05 | 107.05 | 0.7 % | sample | -0.9 % | 1.9 % | no different | 107.05 | 258.93 | 10338 | 2177 | 219 / 1963 | 2153 | 27.19 | 4.21 | 1.48, 1.44, 1.47, 1.28, 1.37 |
| both-loops | 106.29, 105.16, 105.33, 105.47, 105.88 | 105.47 | 1.1 % | sample | -2.4 % | 2.1 % | better | 105.47 | 265.81 | 10321 | 2443 | 111 / 2332 | 2417 | 33.41 | 4.21 | 1.38, 1.49, 1.27, 1.35, 1.41 |
| both-only | 151.81, 150.83, 151.43, 151.83, 149.70 | 151.43 | 1.4 % | off-O0 | +1.5 % | 3.5 % | no different | 151.43 | 271.93 | 10259 | 0 | 0 / 0 | 0 | 0 | - | 1.27, 1.32, 1.32, 1.41, 1.42 |
| both-loops-only | 151.76, 152.69, 156.37, 151.60, 215.91 | 152.69 | 42.1 % | off-O0 | +2.4 % | 84.2 % | no different | 152.69 | 274.95 | 10319 | 0 | 0 / 0 | 0 | 0 | - | 1.40, 1.46, 1.40, 1.34, 1.43 |

## W2 dev self-compile (s wall; 3 passes)

| arm | runs | median | spread | against | d | n | reading | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0 | 176.22, 176.95, 177.43 | 176.95 | 0.7 % | - | - | - | - | 176.95 | 290.95 | 10214 | - | - | 0 | 0 | - | 1.28, 1.46, 1.28 |
| off-O2 | 168.12, 169.14, 168.20 | 168.20 | 0.6 % | - | - | - | - | 168.20 | 401.69 | 10175 | - | - | 0 | 0 | - | 1.47, 1.33, 1.30 |
| sample | 132.96, 132.98, 132.72 | 132.96 | 0.2 % | - | - | - | - | 132.96 | 267.25 | 10212 | 945 | - | 921 | 16.45 | 3.30 | 1.35, 1.49, 1.37 |
| count | 131.88, 132.83, 131.54 | 131.88 | 1.0 % | sample | -0.8 % | 2.0 % | no different | 131.88 | 279.20 | 10262 | 2919 | - | 2919 | 26.75 | 4.61 | 1.36, 1.37, 1.32 |
| count-loops | 131.44, 131.15, 131.00 | 131.15 | 0.3 % | sample | -1.4 % | 1.0 % | better | 131.15 | 286.54 | 10238 | 3216 | - | 3216 | 33.41 | 4.69 | 1.49, 1.47, 1.46 |
| both | 131.99, 133.59, 131.50 | 131.99 | 1.6 % | sample | -0.7 % | 3.2 % | no different | 131.99 | 282.60 | 10216 | 3028 | 237 / 2777 | 3003 | 29.54 | 3.89 | 1.33, 1.49, 1.29 |
| both-loops | 130.20, 131.68, 131.71 | 131.68 | 1.1 % | sample | -1.0 % | 2.3 % | no different | 131.68 | 288.66 | 10314 | 3268 | 130 / 3138 | 3245 | 34.56 | 4.39 | 1.34, 1.43, 1.34 |

## W3 Hello build (s wall; 5 passes)

| arm | runs | median | spread | against | d | n | reading | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0 | 30.25, 30.14, 30.22, 29.93, 30.33 | 30.22 | 1.3 % | - | - | - | - | 30.22 | 104.00 | 3371 | - | - | 0 | 0 | - | 1.35, 1.47, 1.39, 1.40, 1.45 |
| sample | 29.99, 30.44, 30.56, 30.28, 31.02 | 30.44 | 3.4 % | - | - | - | - | 30.44 | 106.18 | 3429 | 5 | - | 5 | 0.11 | 7.15 | 1.28, 1.39, 1.36, 1.46, 1.30 |
| count | 30.61, 30.68, 31.04, 30.59, 30.54 | 30.61 | 1.6 % | sample | +0.6 % | 6.8 % | no different | 30.61 | 106.91 | 3433 | 26 | - | 26 | 0.23 | 4.28 | 1.37, 1.30, 1.40, 1.29, 1.33 |
| count-loops | 30.58, 31.05, 30.65, 30.92, 30.72 | 30.72 | 1.5 % | sample | +0.9 % | 6.8 % | no different | 30.72 | 107.40 | 3473 | 34 | - | 34 | 0.42 | 4.30 | 1.48, 1.41, 1.45, 1.32, 1.48 |
| both | 30.40, 31.77, 30.51, 30.41, 30.79 | 30.51 | 4.5 % | sample | +0.2 % | 9.0 % | no different | 30.51 | 106.48 | 3445 | 30 | 5 / 26 | 30 | 0.34 | 4.13 | 1.27, 1.45, 1.42, 1.48, 1.35 |
| both-loops | 31.05, 30.49, 30.84, 30.57, 30.99 | 30.84 | 1.8 % | sample | +1.3 % | 6.8 % | no different | 30.84 | 107.61 | 3450 | 36 | 3 / 33 | 36 | 0.43 | 4.25 | 1.43, 1.30, 1.27, 1.32, 1.37 |

## W4 Bench jit-core (ms geomean (held-out half); 2 passes)

| arm | runs | median | spread | against | d | n | reading | whole list ms | tuning half ms | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0 | 169.11 | 169.11 | 0.0 % | - | - | - | - | 190.09 | 207.11 | 245.32 | 725.30 | 698.5 | 0 | - | 0 | 0 | - | 1.14 |
| sample | 78.79 | 78.79 | 0.0 % | - | - | - | - | 94.25 | 107.49 | 183.58 | 689.57 | 704.1 | 112 | - | 111 | 2.80 | 0.42 | 1.42 |
| count | 93.19, 94.86 | 94.02 | 1.8 % | sample | +19.3 % | 3.6 % | not read (under 3 passes) | 108.47 | 120.47 | 189.10 | 692.60 | 709.6 | 140.00 | - | 140.00 | 2.06 | 0.40 | 1.35, 1.28 |
| count-loops | 76.73, 77.31 | 77.02 | 0.8 % | sample | -2.2 % | 1.5 % | not read (under 3 passes) | 91.20 | 103.24 | 184.00 | 695.55 | 711.7 | 193.00 | - | 193.00 | 3.89 | 0.40 | 1.37, 1.32 |
| both | 77.48, 77.14 | 77.31 | 0.4 % | sample | -1.9 % | 1.0 % | not read (under 3 passes) | 91.62 | 103.77 | 184.00 | 693.63 | 712.2 | 179.00 | 52.00 / 128.00 | 178.00 | 3.44 | 0.40 | 1.44, 1.46 |
| both-loops | 77.08, 76.67 | 76.88 | 0.5 % | sample | -2.4 % | 1.1 % | not read (under 3 passes) | 90.73 | 102.46 | 184.90 | 697.73 | 711.8 | 194.00 | 6.00 / 188.00 | 193.00 | 3.92 | 0.40 | 1.27, 1.27 |
| both-only | 173.34, 173.43 | 173.39 | 0.0 % | off-O0 | +2.5 % | 1.0 % | not read (under 3 passes) | 193.19 | 209.14 | 250.44 | 733.81 | 704.2 | 0.00 | 0.00 / 0.00 | 0.00 | 0.00 | - | 1.42, 1.33 |
| both-loops-only | 177.61 | 177.61 | 0.0 % | off-O0 | +5.0 % | 1.0 % | not read (under 3 passes) | 196.35 | 211.33 | 251.14 | 731.20 | 703.2 | 0 | 0 / 0 | 0 | 0 | - | 1.37 |

The figure is the geomean of the held-out half; W4's peak RSS is the geomean over the 26 workloads; picked, tiered and tier lowering are sums over the 26 workloads of the per-workload medians; first publication is the median over the workloads that tiered.

whole list against sample: count +15.1 % (not read); count-loops -3.2 % (not read); both -2.8 % (not read); both-loops -3.7 % (not read)

tuning half against sample: count +12.1 % (not read); count-loops -4.0 % (not read); both -3.5 % (not read); both-loops -4.7 % (not read)

| jit-core workload | sample | count | count-loops | both | both-loops |
|---|---|---|---|---|---|
| array-map-captured | 35 | 34.50 | 30.50 | 32.00 | 29.50 |
| base64 | 119 | 185.50 | 119.00 | 119.50 | 120.50 |
| binary-trees | 114 | 113.50 | 113.50 | 114.50 | 113.00 |
| bytes-dynamic | 98 | 141.00 | 102.50 | 100.50 | 102.00 |
| cb-list-filter-pap | 73 | 137.00 | 69.50 | 71.00 | 70.00 |
| ctor-tokens | 28 | 33.50 | 28.00 | 28.50 | 28.50 |
| dc-list-mapn | 155 | 185.50 | 157.00 | 156.00 | 155.00 |
| dict | 149 | 148.00 | 147.00 | 151.00 | 150.50 |
| fib | 145 | 148.00 | 143.50 | 146.00 | 145.50 |
| hashed-spine | 52 | 68.50 | 51.50 | 52.50 | 52.50 |
| hot-lambda | 117 | 116.50 | 117.00 | 118.00 | 118.50 |
| json | 71 | 73.50 | 73.00 | 73.00 | 71.00 |
| kernel-callbacks | 97 | 152.50 | 90.50 | 92.00 | 92.50 |
| list-fold | 65 | 68.00 | 48.50 | 40.00 | 41.50 |
| list-map | 58 | 101.50 | 54.50 | 53.00 | 54.50 |
| list-prepend-append | 64 | 88.00 | 63.00 | 65.00 | 62.50 |
| mandelbrot | 200 | 200.00 | 200.50 | 200.00 | 200.50 |
| matmul | 110 | 110.50 | 112.50 | 113.00 | 110.50 |
| merkletrees | 188 | 189.00 | 188.50 | 187.50 | 187.00 |
| nbody | 127 | 125.00 | 123.00 | 125.00 | 123.50 |
| seqdict-int | 97 | 92.50 | 85.50 | 92.00 | 85.50 |
| set-algebra | 134 | 130.00 | 129.00 | 129.00 | 125.00 |
| spectral-norm | 100 | 100.50 | 101.00 | 99.00 | 101.50 |
| string-append | 86 | 94.50 | 84.00 | 87.00 | 85.00 |
| string-search-split-rope | 86 | 99.00 | 84.50 | 83.00 | 85.00 |
| word-freq | 132 | 136.00 | 124.00 | 130.50 | 124.50 |

## W6a LongCalls (s wall; 3 passes)

| arm | runs | median | spread | against | d | n | reading | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0 | 8.54, 8.55, 8.57 | 8.55 | 0.4 % | - | - | - | - | 8.55 | 8.67 | 88 | - | - | 0 | 0 | - | 1.38, 1.20, 1.13 |
| sample | 5.59, 5.60, 5.61 | 5.60 | 0.4 % | - | - | - | - | 5.60 | 5.70 | 92 | 1 | - | 1 | 0.01 | 0.06 | 1.35, 1.16, 1.11 |
| count | 8.64, 8.65, 8.64 | 8.64 | 0.1 % | sample | +54.3 % | 1.0 % | worse | 8.64 | 8.75 | 87 | 0 | - | 0 | 0 | - | 1.30, 1.20, 1.10 |
| count-loops | 5.55, 5.55, 5.58 | 5.55 | 0.5 % | sample | -0.9 % | 1.1 % | no different | 5.55 | 5.67 | 92 | 1 | - | 1 | 0.01 | 0.05 | 1.27, 1.16, 1.08 |
| both | 5.61, 5.63, 5.62 | 5.62 | 0.4 % | sample | +0.4 % | 1.0 % | no different | 5.62 | 5.72 | 93 | 1 | 1 / 0 | 1 | 0.01 | 0.06 | 1.25, 1.23, 1.15 |
| both-loops | 5.62, 5.59, 5.61 | 5.61 | 0.5 % | sample | +0.2 % | 1.1 % | no different | 5.61 | 5.71 | 94 | 1 | 0 / 1 | 1 | 0.01 | 0.05 | 1.21, 1.21, 1.14 |

## W6b ShortCalls (s wall; 5 passes)

| arm | runs | median | spread | against | d | n | reading | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| off-O0 | 3.67, 3.68, 3.85, 3.68, 3.62 | 3.68 | 6.2 % | - | - | - | - | 3.68 | 4.16 | 110 | - | - | 0 | 0 | - | 1.08, 1.11, 1.08, 1.06, 1.15 |
| sample | 3.78, 3.83, 3.72, 3.70, 3.71 | 3.72 | 3.5 % | - | - | - | - | 3.72 | 4.19 | 113 | 1 | - | 1 | 0.00 | 0.07 | 1.07, 1.10, 1.08, 1.30, 1.14 |
| count | 4.11, 4.17, 4.08, 4.17, 4.22 | 4.17 | 3.4 % | sample | +12.1 % | 7.0 % | worse | 4.17 | 4.63 | 113 | 1 | - | 1 | 0.01 | 0.06 | 1.06, 1.05, 1.07, 1.30, 1.21 |
| count-loops | 4.78, 4.84, 4.77, 4.91, 4.74 | 4.78 | 3.6 % | sample | +28.5 % | 7.1 % | worse | 4.78 | 5.29 | 113 | 2 | - | 1 | 0.02 | 0.06 | 1.06, 1.05, 1.06, 1.27, 1.19 |
| both | 4.23, 4.25, 4.12, 4.20, 4.07 | 4.20 | 4.3 % | sample | +12.9 % | 8.6 % | worse | 4.20 | 4.69 | 114 | 1 | 0 / 1 | 1 | 0.01 | 0.06 | 1.06, 1.04, 1.09, 1.25, 1.18 |
| both-loops | 4.81, 4.93, 4.96, 4.81, 4.76 | 4.81 | 4.2 % | sample | +29.3 % | 8.3 % | worse | 4.81 | 5.32 | 114 | 2 | 0 / 2 | 1 | 0.02 | 0.06 | 1.05, 1.12, 1.09, 1.23, 1.16 |

## The rule's word for each arm against sample

The 6.5 rule over the optimized-mode workloads taken here with at least 3 passes (W5 json-long was not retaken; a workload that is not read counts as neither better nor worse): better if better on W1 or W3 and worse on none; worse if worse on any and better on none; mixed if both; else no different.

| arm | W1 | W2 (not in the rule) | W3 | W4 held-out | W6a | W6b | word |
|---|---|---|---|---|---|---|---|
| count | no different | no different | no different | not read (under 3 passes) | worse | worse | **no different** |
| count-loops | no different | better | no different | not read (under 3 passes) | no different | worse | **no different** |
| both | no different | no different | no different | not read (under 3 passes) | no different | worse | **no different** |
| both-loops | better | no different | no different | not read (under 3 passes) | no different | worse | **better** |

## Wrong picks and misses against step 00's hot lists (W1, W2)

| workload | arm | pass | picks | oracle | hits | precision | recall | recall by hot time | wasted tier work | picks by sample: n, precision | picks by count: n, precision | hot-list units only this source found |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| W1 | sample | p1 | 841 | 781 | 636 | 0.756 | 0.814 | 0.970 | 0.186 | - | - | - |
| W1 | sample | p2 | 839 | 781 | 637 | 0.759 | 0.816 | 0.971 | 0.181 | - | - | - |
| W1 | sample | p3 | 832 | 781 | 643 | 0.773 | 0.823 | 0.972 | 0.183 | - | - | - |
| W1 | sample | p4 | 847 | 781 | 638 | 0.753 | 0.817 | 0.971 | 0.186 | - | - | - |
| W1 | sample | p5 | 854 | 781 | 654 | 0.766 | 0.837 | 0.971 | 0.173 | - | - | - |
| W1 | count | p1 | 2094 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.463 | - | - | - |
| W1 | count | p2 | 2095 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.461 | - | - | - |
| W1 | count | p3 | 2095 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.460 | - | - | - |
| W1 | count | p4 | 2094 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.459 | - | - | - |
| W1 | count | p5 | 2094 | 781 | 737 | 0.352 | 0.944 | 0.990 | 0.460 | - | - | - |
| W1 | count-loops | p1 | 2389 | 781 | 770 | 0.322 | 0.986 | 0.998 | 0.553 | - | - | - |
| W1 | count-loops | p2 | 2389 | 781 | 770 | 0.322 | 0.986 | 0.998 | 0.557 | - | - | - |
| W1 | count-loops | p3 | 2390 | 781 | 770 | 0.322 | 0.986 | 0.998 | 0.555 | - | - | - |
| W1 | count-loops | p4 | 2389 | 781 | 770 | 0.322 | 0.986 | 0.998 | 0.555 | - | - | - |
| W1 | count-loops | p5 | 2390 | 781 | 770 | 0.322 | 0.986 | 0.998 | 0.556 | - | - | - |
| W1 | both | p1 | 2176 | 781 | 759 | 0.349 | 0.972 | 0.996 | 0.472 | 227, 0.546 | 1949, 0.326 | sample 103, count 209 |
| W1 | both | p2 | 2183 | 781 | 765 | 0.350 | 0.980 | 0.997 | 0.469 | 222, 0.536 | 1961, 0.329 | sample 101, count 213 |
| W1 | both | p3 | 2176 | 781 | 763 | 0.351 | 0.977 | 0.997 | 0.466 | 213, 0.526 | 1963, 0.332 | sample 92, count 205 |
| W1 | both | p4 | 2177 | 781 | 758 | 0.348 | 0.971 | 0.996 | 0.473 | 208, 0.500 | 1969, 0.332 | sample 88, count 208 |
| W1 | both | p5 | 2187 | 781 | 764 | 0.349 | 0.978 | 0.997 | 0.467 | 219, 0.489 | 1968, 0.334 | sample 95, count 216 |
| W1 | both-loops | p1 | 2445 | 781 | 776 | 0.317 | 0.994 | 0.999 | 0.556 | 111, 0.342 | 2334, 0.316 | sample 29, count 235 |
| W1 | both-loops | p2 | 2446 | 781 | 773 | 0.316 | 0.990 | 0.999 | 0.562 | 106, 0.349 | 2340, 0.315 | sample 29, count 248 |
| W1 | both-loops | p3 | 2443 | 781 | 774 | 0.317 | 0.991 | 0.999 | 0.564 | 115, 0.304 | 2328, 0.317 | sample 25, count 246 |
| W1 | both-loops | p4 | 2443 | 781 | 776 | 0.318 | 0.994 | 0.999 | 0.559 | 115, 0.296 | 2328, 0.319 | sample 27, count 246 |
| W1 | both-loops | p5 | 2437 | 781 | 772 | 0.317 | 0.988 | 0.998 | 0.559 | 105, 0.295 | 2332, 0.318 | sample 24, count 242 |
| W2 | sample | p1 | 945 | 864 | 708 | 0.749 | 0.819 | 0.971 | 0.163 | - | - | - |
| W2 | sample | p2 | 982 | 864 | 711 | 0.724 | 0.823 | 0.970 | 0.191 | - | - | - |
| W2 | sample | p3 | 914 | 864 | 692 | 0.757 | 0.801 | 0.965 | 0.147 | - | - | - |
| W2 | count | p1 | 2919 | 864 | 802 | 0.275 | 0.928 | 0.986 | 0.468 | - | - | - |
| W2 | count | p2 | 2920 | 864 | 802 | 0.275 | 0.928 | 0.986 | 0.468 | - | - | - |
| W2 | count | p3 | 2919 | 864 | 802 | 0.275 | 0.928 | 0.986 | 0.472 | - | - | - |
| W2 | count-loops | p1 | 3216 | 864 | 854 | 0.266 | 0.988 | 0.997 | 0.519 | - | - | - |
| W2 | count-loops | p2 | 3216 | 864 | 854 | 0.266 | 0.988 | 0.997 | 0.517 | - | - | - |
| W2 | count-loops | p3 | 3213 | 864 | 854 | 0.266 | 0.988 | 0.997 | 0.519 | - | - | - |
| W2 | both | p1 | 3031 | 864 | 833 | 0.275 | 0.964 | 0.995 | 0.476 | 236, 0.525 | 2795, 0.254 | sample 113, count 216 |
| W2 | both | p2 | 3028 | 864 | 836 | 0.276 | 0.968 | 0.995 | 0.474 | 254, 0.551 | 2774, 0.251 | sample 117, count 204 |
| W2 | both | p3 | 3014 | 864 | 838 | 0.278 | 0.970 | 0.995 | 0.476 | 237, 0.561 | 2777, 0.254 | sample 110, count 194 |
| W2 | both-loops | p1 | 3260 | 864 | 856 | 0.263 | 0.991 | 0.998 | 0.526 | 124, 0.411 | 3136, 0.257 | sample 37, count 240 |
| W2 | both-loops | p2 | 3268 | 864 | 856 | 0.262 | 0.991 | 0.998 | 0.533 | 130, 0.377 | 3138, 0.257 | sample 40, count 255 |
| W2 | both-loops | p3 | 3278 | 864 | 858 | 0.262 | 0.993 | 0.999 | 0.533 | 138, 0.341 | 3140, 0.258 | sample 37, count 264 |

## Detection lag (seconds from a unit's first call; median over the passes of each quantile)

| workload | arm | verdict lag p50 | p90 | tier-1 lag p50 | p90 | first publication s | last publication s |
|---|---|---|---|---|---|---|---|
| W1 | sample | 6.898 | 34.981 | 6.907 | 34.991 | 4.35 | 90.10 |
| W1 | count | 3.682 | 21.949 | 3.700 | 21.973 | 4.25 | 88.02 |
| W1 | count-loops | 2.845 | 20.430 | 2.876 | 20.475 | 4.21 | 87.24 |
| W1 | both | 3.671 | 22.277 | 3.687 | 22.294 | 4.21 | 88.79 |
| W1 | both-loops | 2.847 | 20.389 | 2.866 | 20.396 | 4.21 | 87.17 |
| W2 | sample | 8.901 | 47.824 | 8.916 | 47.829 | 3.30 | 116.62 |
| W2 | count | 5.160 | 31.218 | 5.182 | 31.243 | 4.61 | 115.24 |
| W2 | count-loops | 4.573 | 30.073 | 4.578 | 30.081 | 4.69 | 114.44 |
| W2 | both | 5.074 | 30.569 | 5.099 | 30.590 | 3.89 | 115.59 |
| W2 | both-loops | 4.475 | 30.123 | 4.511 | 30.180 | 4.39 | 115.05 |
| W3 | sample | 0.456 | 3.692 | 1.818 | 4.788 | 7.15 | 9.35 |
| W3 | count | 3.876 | 3.908 | 3.886 | 3.916 | 4.28 | 6.24 |
| W3 | count-loops | 3.934 | 3.972 | 3.943 | 3.977 | 4.30 | 12.62 |
| W3 | both | 3.746 | 3.864 | 3.755 | 3.871 | 4.13 | 12.55 |
| W3 | both-loops | 3.606 | 3.885 | 3.670 | 3.894 | 4.25 | 12.64 |
| W6a | sample | 0.017 | 0.017 | 0.024 | 0.024 | 0.06 | 0.06 |
| W6a | count-loops | 0.006 | 0.006 | 0.016 | 0.016 | 0.05 | 0.05 |
| W6a | both | 0.017 | 0.017 | 0.026 | 0.026 | 0.06 | 0.06 |
| W6a | both-loops | 0.006 | 0.006 | 0.017 | 0.017 | 0.05 | 0.05 |
| W6b | sample | 0.020 | 0.020 | 0.029 | 0.029 | 0.07 | 0.07 |
| W6b | count | 0.005 | 0.005 | 0.016 | 0.016 | 0.06 | 0.06 |
| W6b | count-loops | 0.009 | 0.009 | 0.017 | 0.017 | 0.06 | 0.06 |
| W6b | both | 0.009 | 0.009 | 0.021 | 0.021 | 0.06 | 0.06 |
| W6b | both-loops | 0.008 | 0.008 | 0.018 | 0.018 | 0.06 | 0.06 |

## Single runs (the sweep; not decision-grade)

| workload | row | label | figure | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | load | setting |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| W1 | sample | sweepT1 | 106.12 | 106.12 | 266.55 | 10461 | 2231 | - | 2189 | 35.41 | 2.55 | 1.45 | ECO_RUN_TIER_HOT_MS=1 |
| W1 | sample | sweepT3 | 106.00 | 106.00 | 265.02 | 10350 | 2186 | - | 2147 | 34.09 | 3.01 | 1.42 | ECO_RUN_TIER_HOT_MS=3 |
| W1 | both-loops | sweepT10N102400 | 106.48 | 106.48 | 268.48 | 10384 | 2438 | 106 / 2332 | 2413 | 33.90 | 3.15 | 1.45 | ECO_RUN_TIER_TEST_DETECT=both-loops ECO_RUN_TIER_HOT_MS=10 ECO_RUN_TIER_TEST_HOT_CALLS=102400 |
| W1 | both-loops | sweepT3 | 106.03 | 106.03 | 275.47 | 10385 | 3058 | 1375 / 1683 | 3022 | 42.34 | 2.92 | 1.45 | ECO_RUN_TIER_TEST_DETECT=both-loops ECO_RUN_TIER_HOT_MS=3 |
| W1 | both-loops | sweepT1 | 105.55 | 105.55 | 277.14 | 10438 | 3100 | 1451 / 1649 | 3062 | 43.61 | 2.79 | 1.36 | ECO_RUN_TIER_TEST_DETECT=both-loops ECO_RUN_TIER_HOT_MS=1 |
| W1 | off-O2 | rb9 | 141.72 | 141.72 | 387.56 | 10198 | - | - | 0 | 0 | - | 1.27 |  |
| W1 | off-O0 | rb9 | 149.42 | 149.42 | 267.20 | 10311 | - | - | 0 | 0 | - | 1.40 |  |
| W1 | sample | rebase | 107.25 | 107.25 | 245.77 | 10253 | 832 | - | 806 | 15.32 | 2.98 | 1.27 |  |
| W1 | both-loops | rebase | 105.52 | 105.52 | 265.63 | 10343 | 2444 | 118 / 2326 | 2418 | 33.21 | 4.24 | 1.39 | ECO_RUN_TIER_TEST_DETECT=both-loops |
