### Per-category geometric means (JVM / native, native sizes)

| category | n | steady: phase 5 final | **phase 6** | default: phase 5 final | **phase 6** | JVM MiB steady: phase 5 | **phase 6** |
|---|---:|---:|---:|---:|---:|---:|---:|
| numeric & bitwise | 14 | 1.33 | **1.28** | 1.39 | **1.36** | 578 | **547** |
| classic programs | 14 | 1.00 | **1.06** | 1.02 | **1.06** | 870 | **834** |
| lists | 15 | 2.14 | **1.18** | 2.17 | **1.30** | 848 | **536** |
| dicts & sets (elm/core) | 13 | 0.95 | **0.94** | 1.00 | **0.99** | 1584 | **1290** |
| strings | 20 | 0.69 | **0.69** | 0.75 | **0.74** | 593 | **586** |
| string-search forms | 13 | 1.99 | **0.87** | 2.03 | **0.90** | 271 | **297** |
| bytes | 11 | 1.14 | **0.65** | 1.40 | **0.79** | 3045 | **2449** |
| json | 22 | 0.74 | **0.71** | 0.79 | **0.76** | 1765 | **1654** |
| parsers | 5 | 0.52 | **0.72** | 0.60 | **0.76** | 1677 | **1277** |
| arrays | 16 | 1.76 | **1.70** | 1.92 | **1.84** | 508 | **506** |
| flatarray (eco/system) | 14 | 0.80 | **0.77** | 0.87 | **0.85** | 438 | **435** |
| ctor-* | 6 | 0.81 | **0.80** | 0.88 | **1.10** | 903 | **1026** |
| callbacks & kernel calls | 27 | 0.79 | **0.70** | 0.84 | **0.73** | 1089 | **960** |
| seqdict / seqset / kv (eco/system) | 32 | 0.90 | **0.88** | 0.95 | **0.95** | 2587 | **1926** |
| hashing / hash-consing (eco/system) | 7 | 1.15 | **1.06** | 1.14 | **1.06** | 958 | **834** |
| **all** | 229 | 1.02 | **0.89** | 1.08 | **0.96** | 1014 | **896** |
| native >= 10 ms | 226 | 1.00 | **0.88** | 1.07 | **0.94** | 1049 | **925** |

Of the 226 workloads with a native median of at least 10 ms: 94 faster on the JVM (< 0.8), 85 at parity (0.8-1.25), 32 1.25-2x slower, 11 2-5x slower and 4 5x or more slower.

#### 10 best (steady, phase 6)

| ratio | workload | native → JVM ms | phase 5 final ratio |
|---:|---|---|---:|
| 0.12 | list-fold | 144 → 17 | 0.16 |
| 0.14 | cb-string-map-kernel | 97 → 14 | 0.16 |
| 0.16 | cb-bytes-map-lambda | 90 → 14 | 0.16 |
| 0.22 | list-map | 63 → 14 | 0.70 |
| 0.26 | float-sum | 57 → 15 | 0.53 |
| 0.30 | string-slice-large | 30 → 9 | 0.33 |
| 0.33 | fasta | 274 → 90 | 0.33 |
| 0.33 | list-filter | 24 → 8 | 1.08 |
| 0.34 | adler32 | 123 → 42 | 0.40 |
| 0.35 | jr-rows-decode-value | 124 → 44 | 0.40 |

#### 10 worst (steady, phase 6)

| ratio | workload | native → JVM ms | phase 5 final ratio |
|---:|---|---|---:|
| 9.30 | floyd-warshall | 184 → 1711 | 9.46 |
| 8.84 | array-get-seq-1m | 157 → 1388 | 9.10 |
| 5.46 | array-get-1k | 89 → 486 | 5.43 |
| 5.22 | array-get-32 | 101 → 527 | 5.28 |
| 4.99 | matmul | 149 → 744 | 4.92 |
| 4.32 | array-get-1m-float | 76 → 328 | 3.98 |
| 4.08 | array-get-1m | 77 → 314 | 4.19 |
| 3.79 | array-bsearch-1m | 886 → 3355 | 3.93 |
| 3.41 | sexpr | 141 → 481 | 0.55 |
| 2.89 | ja-decode-handwritten | 177 → 512 | 3.20 |

### The phase-6 rows (N = 3 processes; steady; min / median of process medians)

| row | native med (baseline) | JVM baseline min / med | **JVM phase 6 min / med** | process medians | med after/before | **ratio to native** | baseline ratio | peak MiB before → after |
|---|---:|---:|---:|---|---:|---:|---:|---|
| bytes-frame | 107 | 1670 / 1698 | **138 / 141** | 138 / 141 / 141 | 0.08 | **1.32x** | 15.87x | 943 → 930 |
| bytes-frame-prefixed | 138 | 1740 / 1743 | **183 / 184** | 184 / 186 / 183 | 0.11 | **1.33x** | 12.63x | 932 → 933 |
| string-search-contains-flat | 76 | 180 / 185 | **44 / 44** | 45 / 44 / 44 | 0.24 | **0.58x** | 2.43x | 96 → 149 |
| string-search-contains-utf8 | 76 | 290 / 310 | **73 / 75** | 75 / 75 / 73 | 0.24 | **0.99x** | 4.08x | 92 → 92 |
| string-search-contains-rope | 125 | 266 / 270 | **65 / 65** | 68 / 65 / 65 | 0.24 | **0.52x** | 2.16x | 89 → 90 |
| string-search-indexes-flat | 100 | 170 / 184 | **59 / 60** | 60 / 59 / 60 | 0.33 | **0.60x** | 1.84x | 155 → 214 |
| string-search-indexes-utf8 | 108 | 274 / 285 | **100 / 100** | 100 / 100 / 101 | 0.35 | **0.93x** | 2.64x | 94 → 164 |
| string-search-indexes-rope | 59 | 149 / 150 | **53 / 55** | 56 / 53 / 55 | 0.37 | **0.93x** | 2.54x | 95 → 161 |
| string-search-split-flat | 68 | 125 / 127 | **52 / 52** | 52 / 52 / 53 | 0.41 | **0.76x** | 1.87x | 194 → 503 |
| string-search-split-utf8 | 133 | 323 / 326 | **150 / 150** | 150 / 152 / 150 | 0.46 | **1.13x** | 2.45x | 366 → 973 |
| string-search-split-rope | 81 | 204 / 205 | **90 / 91** | 91 / 90 / 93 | 0.44 | **1.12x** | 2.53x | 361 → 377 |
| string-search-affix-flat | 122 | 120 / 121 | **123 / 127** | 128 / 127 / 123 | 1.05 | **1.04x** | 0.99x | 1249 → 807 |
| string-search-affix-utf8 | 104 | 181 / 182 | **188 / 191** | 196 / 191 / 188 | 1.05 | **1.84x** | 1.75x | 2701 → 724 |
| string-search-affix-rope | 147 | 53 / 54 | **57 / 57** | 57 / 57 / 58 | 1.06 | **0.39x** | 0.37x | 963 → 934 |
| string-search-rope-tiny-leaves | 51 | 199 / 205 | **85 / 85** | 85 / 86 / 85 | 0.41 | **1.67x** | 4.02x | 370 → 948 |
| string-html-scan | 86 | 95 / 108 | **80 / 80** | 81 / 80 / 80 | 0.74 | **0.93x** | 1.26x | 949 → 942 |
| list-take-drop (N=5) | 12 | 101 / 101 | **33 / 34** | 47 / 33 / 46 / 34 / 33 | 0.34 | **2.83x** | 8.42x | 931 → 928 |
| list-append (N=5) | 17 | 92 / 94 | **31 / 31** | 31 / 31 / 38 / 31 / 31 | 0.33 | **1.82x** | 5.53x | 934 → 929 |
| list-length | 0 | 91 / 91 | **46 / 46** | 46 / 46 / 46 | 0.51 | **-** | - | 70 → 71 |
| list-reverse (N=5) | 25 | 72 / 72 | **39 / 39** | 39 / 41 / 39 / 39 / 39 | 0.54 | **1.56x** | 2.88x | 2686 → 2685 |
| list-foldr | 63 | 105 / 105 | **101 / 105** | 101 / 105 / 109 | 1.00 | **1.67x** | 1.67x | 927 → 929 |
| list-indexed-map (N=5) | 21 | 36 / 36 | **22 / 24** | 26 / 26 / 22 / 22 / 24 | 0.67 | **1.14x** | 1.71x | 2685 → 1012 |
| list-map-cons (N=5) | 40 | 73 / 78 | **42 / 53** | 66 / 44 / 53 / 42 / 54 | 0.68 | **1.32x** | 1.95x | 2686 → 2677 |
| list-filter-map (N=5) | 40 | 35 / 37 | **30 / 30** | 30 / 30 / 31 / 31 / 30 | 0.81 | **0.75x** | 0.93x | 2684 → 928 |
| list-map (N=5) | 57 | 29 / 29 | **13 / 16** | 13 / 16 / 25 / 14 / 22 | 0.55 | **0.28x** | 0.51x | 2332 → 2182 |
| list-walk-map | 73 | 138 / 144 | **102 / 102** | 104 / 102 / 102 | 0.71 | **1.40x** | 1.97x | 66 → 64 |
| list-walk-take | 93 | 135 / 135 | **109 / 112** | 112 / 109 / 115 | 0.83 | **1.20x** | 1.45x | 66 → 64 |
| cb-list-accessor (N=5) | 83 | 133 / 134 | **89 / 89** | 89 / 89 / 90 / 89 / 91 | 0.66 | **1.07x** | 1.61x | 2692 → 2688 |
| cb-list-map2-kernel | 69 | 102 / 102 | **75 / 77** | 77 / 75 / 78 | 0.75 | **1.12x** | 1.48x | 2696 → 1217 |
| cb-list-any-kernel (N=5) | 21 | 53 / 64 | **26 / 28** | 28 / 35 / 26 / 35 / 26 | 0.44 | **1.33x** | 3.05x | 89 → 87 |
| dc-list-mapn | 61 | 43 / 47 | **38 / 38** | 39 / 38 / 38 | 0.81 | **0.62x** | 0.77x | 3623 → 2093 |
| hot-lambda | 123 | 151 / 154 | **91 / 91** | 91 / 91 / 98 | 0.59 | **0.74x** | 1.25x | 2683 → 2681 |
| list-short (N=5) | 51 | 46 / 46 | **29 / 30** | 30 / 29 / 30 / 30 / 31 | 0.65 | **0.59x** | 0.90x | 2683 → 927 |
| nqueens | 395 | 175 / 178 | **154 / 155** | 154 / 155 / 160 | 0.87 | **0.39x** | 0.45x | 925 → 927 |
| sudoku | 116 | 149 / 150 | **147 / 149** | 147 / 149 / 154 | 0.99 | **1.28x** | 1.29x | 944 → 945 |
| sort | 121 | 142 / 143 | **128 / 133** | 128 / 134 / 133 | 0.93 | **1.10x** | 1.18x | 2174 → 613 |
| base64 | 128 | 110 / 113 | **108 / 113** | 115 / 113 / 108 | 1.00 | **0.88x** | 0.88x | 5435 → 4724 |
| utf8-bytes (N=5) | 84 | 67 / 68 | **56 / 58** | 62 / 56 / 58 / 65 / 58 | 0.85 | **0.69x** | 0.81x | 3892 → 2993 |
| adler32 | 124 | 51 / 51 | **42 / 42** | 42 / 45 / 42 | 0.82 | **0.34x** | 0.41x | 4357 → 4474 |
| bytes-dynamic (N=5) | 92 | 58 / 58 | **32 / 34** | 33 / 39 / 32 / 34 / 50 | 0.59 | **0.37x** | 0.63x | 5336 → 3574 |
| bytes-static | 63 | 51 / 72 | **42 / 43** | 44 / 42 / 43 | 0.60 | **0.68x** | 1.14x | 4337 → 3430 |

### Slower than before by more than 10% (JVM steady median)

Full suite (N=1) against the phase-5 final tree (N=1), and the phase-6 rows (N=3) against phase6-baseline (N=3).

| workload | source | before → after ms | x | native before → after |
|---|---|---|---:|---|
| sexpr | full N=1 vs phase-5 final | 79 → 481 | 6.09 | 143 → 141 |
| levenshtein | full N=1 vs phase-5 final | 38 → 78 | 2.05 | 175 → 176 |
| fannkuch-redux | full N=1 vs phase-5 final | 163 → 275 | 1.69 | 157 → 156 |
| word-freq | full N=1 vs phase-5 final | 90 → 122 | 1.36 | 120 → 125 |
| string-concat | full N=1 vs phase-5 final | 37 → 47 | 1.27 | 58 → 60 |
| string-join | full N=1 vs phase-5 final | 43 → 54 | 1.26 | 63 → 64 |
| hashcons-plain | full N=1 vs phase-5 final | 113 → 130 | 1.15 | 112 → 117 |
| binary-format | full N=1 vs phase-5 final | 74 → 84 | 1.14 | 93 → 94 |

### All workloads (phase 6, N = 1)

| category | workload | native ms | JVM default | JVM steady | steady/native | phase 5 final | default/native | JVM MiB |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| numeric & bitwise | fib | 123 | 221 | 225 | 1.83 | 1.63 | 1.80 | 63.1 |
| numeric & bitwise | mandelbrot | 200 | 223 | 223 | 1.11 | 1.11 | 1.11 | 63.8 |
| numeric & bitwise | float-sum | 57 | 29 | 15 | 0.26 | 0.53 | 0.51 | 1851.5 |
| numeric & bitwise | nbody | 139 | 92 | 80 | 0.58 | 0.73 | 0.66 | 2681.7 |
| numeric & bitwise | spectral-norm | 96 | 189 | 188 | 1.96 | 1.97 | 1.97 | 86 |
| numeric & bitwise | fannkuch-redux | 156 | 273 | 275 | 1.76 | 1.04 | 1.75 | 2704.6 |
| numeric & bitwise | nsieve | 196 | 200 | 202 | 1.03 | 1.02 | 1.02 | 934.3 |
| numeric & bitwise | nqueens | 406 | 154 | 148 | 0.36 | 0.45 | 0.38 | 925.4 |
| numeric & bitwise | sha256 | 132 | 220 | 216 | 1.64 | 1.58 | 1.67 | 941.3 |
| numeric & bitwise | matmul | 149 | 724 | 744 | 4.99 | 4.92 | 4.86 | 91.2 |
| numeric & bitwise | nsieve-bits | 114 | 201 | 209 | 1.83 | 1.79 | 1.76 | 931.4 |
| numeric & bitwise | crc32 | 61 | 87 | 81 | 1.33 | 1.38 | 1.43 | 1814.3 |
| numeric & bitwise | prng | 159 | 285 | 281 | 1.77 | 1.78 | 1.79 | 924.4 |
| numeric & bitwise | popcount | 73 | 170 | 172 | 2.36 | 2.53 | 2.33 | 393.6 |
| classic programs | binary-trees | 114 | 124 | 133 | 1.17 | 1.11 | 1.09 | 933.6 |
| classic programs | merkletrees | 174 | 120 | 119 | 0.68 | 0.71 | 0.69 | 2729.1 |
| classic programs | lru | 146 | 176 | 170 | 1.16 | 1.17 | 1.21 | 927.6 |
| classic programs | fasta | 274 | 92 | 90 | 0.33 | 0.33 | 0.34 | 961.6 |
| classic programs | k-nucleotide | 131 | 111 | 106 | 0.81 | 0.86 | 0.85 | 375.5 |
| classic programs | life | 166 | 175 | 175 | 1.05 | 1.10 | 1.05 | 927.4 |
| classic programs | brainfuck | 129 | 291 | 293 | 2.27 | 2.21 | 2.26 | 925.7 |
| classic programs | revcomp | 119 | 56 | 56 | 0.47 | 0.46 | 0.47 | 384.2 |
| classic programs | dijkstra | 86 | 104 | 90 | 1.05 | 1.08 | 1.21 | 888.4 |
| classic programs | word-freq | 125 | 97 | 122 | 0.98 | 0.75 | 0.78 | 2726.7 |
| classic programs | sudoku | 115 | 151 | 151 | 1.31 | 1.30 | 1.31 | 942.2 |
| classic programs | flood-fill | 139 | 208 | 200 | 1.44 | 1.48 | 1.50 | 964.6 |
| classic programs | floyd-warshall | 184 | 1748 | 1711 | 9.30 | 9.46 | 9.50 | 89.5 |
| classic programs | levenshtein | 176 | 80 | 78 | 0.44 | 0.22 | 0.45 | 1413.6 |
| lists | list-map | 63 | 20 | 14 | 0.22 | 0.70 | 0.32 | 1671.2 |
| lists | list-filter | 24 | 10 | 8 | 0.33 | 1.08 | 0.42 | 846.7 |
| lists | list-fold | 144 | 16 | 17 | 0.12 | 0.16 | 0.11 | 924.2 |
| lists | sort | 122 | 134 | 141 | 1.16 | 1.32 | 1.10 | 795.7 |
| lists | list-indexed-map | 21 | 31 | 23 | 1.10 | 1.86 | 1.48 | 927.2 |
| lists | list-filter-map | 40 | 32 | 30 | 0.75 | 1.10 | 0.80 | 927.1 |
| lists | list-foldr | 63 | 101 | 103 | 1.63 | 1.67 | 1.60 | 928.7 |
| lists | list-append | 17 | 38 | 30 | 1.76 | 5.47 | 2.24 | 929.2 |
| lists | list-reverse | 25 | 42 | 39 | 1.56 | 2.92 | 1.68 | 1225.3 |
| lists | list-take-drop | 12 | 41 | 30 | 2.50 | 10.75 | 3.42 | 347.1 |
| lists | list-length | 0 | 46 | 46 | 92.00 | 182.00 | 92.00 | 74.8 |
| lists | list-map-cons | 40 | 53 | 54 | 1.35 | 1.82 | 1.32 | 927.1 |
| lists | list-short | 52 | 32 | 31 | 0.60 | 0.96 | 0.62 | 926.5 |
| lists | list-walk-map | 75 | 107 | 106 | 1.41 | 1.92 | 1.43 | 64.1 |
| lists | list-walk-take | 94 | 111 | 115 | 1.22 | 1.57 | 1.18 | 64 |
| dicts & sets (elm/core) | dict | 158 | 163 | 158 | 1.00 | 0.97 | 1.03 | 2477.6 |
| dicts & sets (elm/core) | dict-algebra | 127 | 151 | 121 | 0.95 | 1.08 | 1.19 | 2723.7 |
| dicts & sets (elm/core) | dict-int | 93 | 77 | 75 | 0.81 | 0.82 | 0.83 | 951.5 |
| dicts & sets (elm/core) | dict-string | 120 | 106 | 109 | 0.91 | 0.91 | 0.88 | 645.7 |
| dicts & sets (elm/core) | dict-tuple | 91 | 94 | 85 | 0.93 | 1.01 | 1.03 | 956.1 |
| dicts & sets (elm/core) | set-algebra | 130 | 140 | 141 | 1.08 | 1.10 | 1.08 | 960.3 |
| dicts & sets (elm/core) | set-distinct | 113 | 117 | 104 | 0.92 | 0.89 | 1.04 | 2719.8 |
| dicts & sets (elm/core) | dict-char-pairs | 162 | 169 | 168 | 1.04 | 1.02 | 1.04 | 946.4 |
| dicts & sets (elm/core) | set-float-pairs | 198 | 197 | 170 | 0.86 | 0.91 | 0.99 | 4638.2 |
| dicts & sets (elm/core) | dict-union-small | 425 | 536 | 557 | 1.31 | 1.30 | 1.26 | 1304.3 |
| dicts & sets (elm/core) | dict-longkey | 364 | 213 | 207 | 0.57 | 0.57 | 0.59 | 1242 |
| dicts & sets (elm/core) | intern-cached-hash | 194 | 194 | 193 | 0.99 | 0.93 | 1.00 | 968.6 |
| dicts & sets (elm/core) | intern-rehash | 102 | 115 | 106 | 1.04 | 1.06 | 1.13 | 384 |
| strings | unicode-string | 55 | 59 | 63 | 1.15 | 1.46 | 1.07 | 2657.7 |
| strings | csv-split | 265 | 148 | 146 | 0.55 | 0.52 | 0.56 | 947.2 |
| strings | string-append | 83 | 43 | 40 | 0.48 | 0.56 | 0.52 | 1051.5 |
| strings | string-join | 64 | 54 | 54 | 0.84 | 0.68 | 0.84 | 1885.9 |
| strings | string-concat | 60 | 47 | 47 | 0.78 | 0.64 | 0.78 | 1952.9 |
| strings | string-callbacks | 39 | 21 | 19 | 0.49 | 0.51 | 0.54 | 931.7 |
| strings | string-eq-prefix | 52 | 32 | 29 | 0.56 | 0.81 | 0.62 | 91 |
| strings | string-eq-same | 85 | 109 | 121 | 1.42 | 1.28 | 1.28 | 355 |
| strings | string-compare-prefix | 123 | 190 | 171 | 1.39 | 1.47 | 1.54 | 2862.2 |
| strings | string-html-scan | 84 | 94 | 82 | 0.98 | 1.27 | 1.12 | 941.6 |
| strings | string-slice-walk | 60 | 57 | 32 | 0.53 | 0.51 | 0.95 | 2685.7 |
| strings | string-fold-unicode | 41 | 32 | 33 | 0.80 | 0.85 | 0.78 | 71.4 |
| strings | string-map-filter | 52 | 48 | 43 | 0.83 | 0.81 | 0.92 | 930.2 |
| strings | string-slice-small | 32 | 21 | 20 | 0.62 | 0.59 | 0.66 | 928.4 |
| strings | string-slice-large | 30 | 9 | 9 | 0.30 | 0.33 | 0.30 | 123.3 |
| strings | string-reverse | 70 | 43 | 40 | 0.57 | 0.57 | 0.61 | 343.4 |
| strings | string-fold-cons | 110 | 85 | 68 | 0.62 | 0.61 | 0.77 | 2695.2 |
| strings | string-rope-thrash-parse | 1 | 1 | 1 | 1.00 | 0.50 | 1.00 | 103.7 |
| strings | string-rope-thrash-any | 3 | 0 | 0 | 0.17 | 0.17 | 0.17 | 63.6 |
| strings | string-eq-mixed | 53 | 86 | 84 | 1.58 | 1.51 | 1.62 | 227.9 |
| string-search forms | string-search-contains-flat | 74 | 45 | 44 | 0.59 | 2.47 | 0.61 | 146.1 |
| string-search forms | string-search-contains-utf8 | 75 | 75 | 77 | 1.03 | 4.21 | 1.00 | 95.5 |
| string-search forms | string-search-contains-rope | 130 | 66 | 65 | 0.50 | 2.15 | 0.51 | 90.6 |
| string-search forms | string-search-indexes-flat | 105 | 62 | 59 | 0.56 | 1.69 | 0.59 | 207.7 |
| string-search forms | string-search-indexes-utf8 | 112 | 102 | 101 | 0.90 | 2.54 | 0.91 | 162.4 |
| string-search forms | string-search-indexes-rope | 59 | 56 | 54 | 0.92 | 2.54 | 0.95 | 160.4 |
| string-search forms | string-search-split-flat | 67 | 54 | 53 | 0.79 | 1.86 | 0.81 | 503.8 |
| string-search forms | string-search-split-utf8 | 134 | 152 | 148 | 1.10 | 2.40 | 1.13 | 378.3 |
| string-search forms | string-search-split-rope | 84 | 97 | 92 | 1.10 | 2.53 | 1.15 | 376.9 |
| string-search forms | string-search-affix-flat | 124 | 131 | 129 | 1.04 | 0.94 | 1.06 | 460 |
| string-search forms | string-search-affix-utf8 | 103 | 193 | 205 | 1.99 | 1.81 | 1.87 | 734.4 |
| string-search forms | string-search-affix-rope | 146 | 68 | 55 | 0.38 | 0.36 | 0.47 | 904 |
| string-search forms | string-search-rope-tiny-leaves | 51 | 89 | 82 | 1.61 | 4.44 | 1.75 | 943.6 |
| bytes | bytes-static | 58 | 68 | 42 | 0.72 | 1.22 | 1.17 | 2636.4 |
| bytes | bytes-dynamic | 88 | 48 | 50 | 0.57 | 0.70 | 0.55 | 3031 |
| bytes | base64 | 124 | 145 | 113 | 0.91 | 0.89 | 1.17 | 4727.2 |
| bytes | utf8-bytes | 86 | 55 | 52 | 0.60 | 0.81 | 0.64 | 1997.9 |
| bytes | binary-format | 94 | 99 | 84 | 0.89 | 0.80 | 1.05 | 2738.8 |
| bytes | adler32 | 123 | 50 | 42 | 0.34 | 0.40 | 0.41 | 4057.8 |
| bytes | bytes-f32-rows | 131 | 82 | 53 | 0.40 | 0.43 | 0.63 | 2568.4 |
| bytes | bytes-u8-rows | 154 | 80 | 55 | 0.36 | 0.44 | 0.52 | 3377.3 |
| bytes | decoded-snapshot | 110 | 62 | 53 | 0.48 | 0.58 | 0.56 | 3047.7 |
| bytes | bytes-frame | 102 | 149 | 139 | 1.36 | 15.74 | 1.46 | 926.3 |
| bytes | bytes-frame-prefixed | 133 | 184 | 185 | 1.39 | 12.59 | 1.38 | 926.9 |
| json | json | 64 | 67 | 54 | 0.84 | 1.05 | 1.05 | 1354.4 |
| json | json-shapes | 145 | 132 | 126 | 0.87 | 0.88 | 0.91 | 2820.3 |
| json | json-decoders | 79 | 62 | 50 | 0.63 | 0.60 | 0.78 | 992.8 |
| json | json-parser | 157 | 118 | 74 | 0.47 | 0.48 | 0.75 | 2745.8 |
| json | json-dict | 147 | 122 | 110 | 0.75 | 0.79 | 0.83 | 2784.9 |
| json | json-encode | 233 | 101 | 101 | 0.43 | 0.45 | 0.43 | 2802.9 |
| json | dc-json-list-map5 | 49 | 35 | 39 | 0.80 | 0.87 | 0.71 | 955.1 |
| json | dc-json-array-dict | 158 | 96 | 91 | 0.58 | 0.54 | 0.61 | 972.1 |
| json | jp-coord-build | 69 | 47 | 43 | 0.62 | 0.59 | 0.68 | 2789 |
| json | jp-coord-encode | 143 | 148 | 120 | 0.84 | 0.82 | 1.03 | 4697.5 |
| json | jp-coord-parse | 200 | 206 | 191 | 0.95 | 0.91 | 1.03 | 2852.6 |
| json | jp-coord-decode | 219 | 237 | 199 | 0.91 | 0.93 | 1.08 | 2919.9 |
| json | jp-coord-decode-value | 140 | 73 | 60 | 0.43 | 0.46 | 0.52 | 2813.5 |
| json | jr-rows-parse | 90 | 108 | 105 | 1.17 | 1.15 | 1.20 | 956.6 |
| json | jr-rows-decode | 210 | 153 | 146 | 0.70 | 0.71 | 0.73 | 510.4 |
| json | jr-rows-decode-value | 124 | 44 | 44 | 0.35 | 0.40 | 0.35 | 356.2 |
| json | jr-rows-field | 16 | 7 | 7 | 0.44 | 0.44 | 0.44 | 294.7 |
| json | ja-roundtrip | 91 | 21 | 36 | 0.40 | 0.45 | 0.23 | 2710 |
| json | ja-encode-text | 176 | 196 | 190 | 1.08 | 1.11 | 1.11 | 967.6 |
| json | ja-encode-handwritten | 226 | 187 | 174 | 0.77 | 0.79 | 0.83 | 2731.8 |
| json | ja-decode-text | 398 | 327 | 322 | 0.81 | 0.82 | 0.82 | 2785.1 |
| json | ja-decode-handwritten | 177 | 519 | 512 | 2.89 | 3.20 | 2.93 | 2708 |
| parsers | expr-parser | 128 | 71 | 69 | 0.54 | 0.53 | 0.55 | 1974.7 |
| parsers | sexpr | 141 | 471 | 481 | 3.41 | 0.55 | 3.34 | 365.6 |
| parsers | csv-parser | 154 | 77 | 68 | 0.44 | 0.50 | 0.50 | 955.9 |
| parsers | lexer | 112 | 64 | 61 | 0.54 | 0.56 | 0.57 | 2069.8 |
| parsers | parser-chomp | 71 | 34 | 32 | 0.45 | 0.46 | 0.48 | 2375.8 |
| arrays | shuffle-sort | 85 | 102 | 105 | 1.24 | 1.23 | 1.20 | 947.8 |
| arrays | array-build | 126 | 86 | 59 | 0.47 | 0.70 | 0.68 | 2771.1 |
| arrays | array-foldr-int | 65 | 48 | 62 | 0.95 | 0.98 | 0.74 | 3013.2 |
| arrays | array-foldl-float | 16 | 18 | 14 | 0.88 | 0.74 | 1.12 | 367.3 |
| arrays | array-foldl-boxed-acc | 69 | 77 | 54 | 0.78 | 0.73 | 1.12 | 3583.7 |
| arrays | array-map-string | 71 | 71 | 68 | 0.96 | 0.96 | 1.00 | 2232.8 |
| arrays | array-map-char | 26 | 15 | 16 | 0.62 | 0.77 | 0.58 | 940.4 |
| arrays | array-map-captured | 27 | 23 | 18 | 0.67 | 0.64 | 0.85 | 1252.7 |
| arrays | array-map-unknown | 68 | 64 | 49 | 0.72 | 0.79 | 0.94 | 1256.7 |
| arrays | array-get-32 | 101 | 503 | 527 | 5.22 | 5.28 | 4.98 | 70.4 |
| arrays | array-get-1k | 89 | 520 | 486 | 5.46 | 5.43 | 5.84 | 74.3 |
| arrays | array-get-1m | 77 | 322 | 314 | 4.08 | 4.19 | 4.18 | 146.6 |
| arrays | array-get-1m-float | 76 | 317 | 328 | 4.32 | 3.98 | 4.17 | 148.8 |
| arrays | array-get-1m-boxed | 216 | 599 | 593 | 2.75 | 2.77 | 2.77 | 412.1 |
| arrays | array-get-seq-1m | 157 | 1398 | 1388 | 8.84 | 9.10 | 8.90 | 101.9 |
| arrays | array-bsearch-1m | 886 | 3431 | 3355 | 3.79 | 3.93 | 3.87 | 111.8 |
| flatarray (eco/system) | flatarray-get-32 | 49 | 31 | 31 | 0.63 | 0.60 | 0.63 | 70.3 |
| flatarray (eco/system) | flatarray-get-1k | 44 | 24 | 24 | 0.55 | 0.53 | 0.55 | 76.3 |
| flatarray (eco/system) | flatarray-get-1m | 17 | 10 | 9 | 0.53 | 0.53 | 0.59 | 126.4 |
| flatarray (eco/system) | flatarray-get-1m-float | 16 | 9 | 8 | 0.50 | 0.50 | 0.56 | 127.2 |
| flatarray (eco/system) | flatarray-get-1m-boxed | 56 | 54 | 53 | 0.95 | 0.96 | 0.96 | 1035.3 |
| flatarray (eco/system) | flatarray-get-seq-1m | 47 | 20 | 19 | 0.40 | 0.43 | 0.43 | 121.8 |
| flatarray (eco/system) | flatarray-bsearch-1m | 233 | 289 | 301 | 1.29 | 1.27 | 1.24 | 85.1 |
| flatarray (eco/system) | flatarray-foldr-int | 48 | 56 | 56 | 1.17 | 1.28 | 1.17 | 3369.5 |
| flatarray (eco/system) | flatarray-foldl-float | 12 | 14 | 12 | 1.00 | 1.08 | 1.17 | 219.7 |
| flatarray (eco/system) | flatarray-foldl-boxed-acc | 58 | 68 | 42 | 0.72 | 0.75 | 1.17 | 3002.7 |
| flatarray (eco/system) | flatarray-map-string | 68 | 76 | 65 | 0.96 | 1.14 | 1.12 | 3887.3 |
| flatarray (eco/system) | flatarray-map-char | 21 | 15 | 13 | 0.62 | 0.76 | 0.71 | 714 |
| flatarray (eco/system) | flatarray-map-captured | 12 | 16 | 14 | 1.17 | 1.17 | 1.33 | 1224.1 |
| flatarray (eco/system) | flatarray-map-unknown | 55 | 54 | 54 | 0.98 | 0.98 | 0.98 | 1234.7 |
| ctor-* | ctor-wrapper | 148 | 330 | 335 | 2.26 | 2.25 | 2.23 | 2679.9 |
| ctor-* | ctor-maybe | 166 | 108 | 109 | 0.66 | 0.66 | 0.65 | 923.7 |
| ctor-* | ctor-step | 164 | 200 | 198 | 1.21 | 1.21 | 1.22 | 2680 |
| ctor-* | ctor-tokens | 84 | 197 | 30 | 0.36 | 0.37 | 2.35 | 2297.9 |
| ctor-* | ctor-sret | 200 | 175 | 171 | 0.85 | 0.89 | 0.88 | 923.7 |
| ctor-* | ctor-known | 165 | 82 | 80 | 0.48 | 0.48 | 0.50 | 82.6 |
| callbacks & kernel calls | kernel-callbacks | 105 | 87 | 79 | 0.75 | 0.78 | 0.83 | 2359.6 |
| callbacks & kernel calls | hot-lambda | 124 | 94 | 93 | 0.75 | 1.24 | 0.76 | 2680.5 |
| callbacks & kernel calls | dc-string-map-filter | 37 | 24 | 23 | 0.62 | 0.57 | 0.65 | 360.8 |
| callbacks & kernel calls | dc-array-map-int | 53 | 30 | 27 | 0.51 | 0.69 | 0.57 | 2856.6 |
| callbacks & kernel calls | dc-array-map-float | 96 | 55 | 39 | 0.41 | 0.43 | 0.57 | 3485 |
| callbacks & kernel calls | dc-array-map-boxed | 100 | 43 | 46 | 0.46 | 0.44 | 0.43 | 3738.3 |
| callbacks & kernel calls | dc-sortwith | 72 | 69 | 64 | 0.89 | 0.92 | 0.96 | 940.5 |
| callbacks & kernel calls | dc-sortby-int | 97 | 124 | 106 | 1.09 | 1.16 | 1.28 | 2991.7 |
| callbacks & kernel calls | dc-sortby-float | 95 | 122 | 98 | 1.03 | 1.07 | 1.28 | 3283.4 |
| callbacks & kernel calls | dc-sortby-string | 91 | 134 | 139 | 1.53 | 1.65 | 1.47 | 990.7 |
| callbacks & kernel calls | dc-list-mapn | 61 | 35 | 39 | 0.64 | 0.69 | 0.57 | 2093.5 |
| callbacks & kernel calls | dc-list-mapn-float | 70 | 21 | 37 | 0.53 | 0.70 | 0.30 | 2539.5 |
| callbacks & kernel calls | dc-regex-replace | 239 | 184 | 180 | 0.75 | 0.75 | 0.77 | 1401.5 |
| callbacks & kernel calls | cb-list-accessor | 82 | 127 | 87 | 1.06 | 1.59 | 1.55 | 2688.4 |
| callbacks & kernel calls | cb-list-any-kernel | 21 | 28 | 36 | 1.71 | 2.14 | 1.33 | 87.2 |
| callbacks & kernel calls | cb-list-filter-pap | 78 | 48 | 47 | 0.60 | 0.68 | 0.62 | 878 |
| callbacks & kernel calls | cb-list-map2-kernel | 67 | 85 | 79 | 1.18 | 1.26 | 1.27 | 1246.4 |
| callbacks & kernel calls | cb-array-filter-kernel | 37 | 30 | 27 | 0.73 | 0.87 | 0.81 | 929.1 |
| callbacks & kernel calls | cb-string-map-kernel | 97 | 15 | 14 | 0.14 | 0.16 | 0.15 | 340.4 |
| callbacks & kernel calls | cb-string-filter-char | 41 | 19 | 18 | 0.44 | 0.44 | 0.46 | 342.9 |
| callbacks & kernel calls | cb-bytes-map-lambda | 90 | 14 | 14 | 0.16 | 0.16 | 0.16 | 118.7 |
| callbacks & kernel calls | ki-compare-list | 71 | 87 | 86 | 1.21 | 1.17 | 1.23 | 347.2 |
| callbacks & kernel calls | ki-starts-with | 59 | 39 | 34 | 0.58 | 0.56 | 0.66 | 935.4 |
| callbacks & kernel calls | ki-char-case | 56 | 50 | 50 | 0.89 | 1.86 | 0.89 | 86.3 |
| callbacks & kernel calls | ki-string-case | 62 | 46 | 42 | 0.68 | 0.71 | 0.74 | 941.7 |
| callbacks & kernel calls | ki-string-to-int | 36 | 63 | 57 | 1.58 | 1.67 | 1.75 | 943.2 |
| callbacks & kernel calls | ki-string-cons | 22 | 20 | 20 | 0.91 | 1.00 | 0.91 | 693.3 |
| seqdict / seqset / kv (eco/system) | seqdict-int | 81 | 71 | 70 | 0.86 | 1.10 | 0.88 | 962.4 |
| seqdict / seqset / kv (eco/system) | seqdict-string | 131 | 136 | 117 | 0.89 | 0.91 | 1.04 | 2789.6 |
| seqdict / seqset / kv (eco/system) | seqdict-tuple | 143 | 153 | 120 | 0.84 | 0.86 | 1.07 | 2792.4 |
| seqdict / seqset / kv (eco/system) | seqdict-custom | 131 | 142 | 117 | 0.89 | 0.92 | 1.08 | 2758.4 |
| seqdict / seqset / kv (eco/system) | seqdict-churn | 139 | 127 | 123 | 0.88 | 0.82 | 0.91 | 935.5 |
| seqdict / seqset / kv (eco/system) | seqdict-update | 133 | 124 | 120 | 0.90 | 0.86 | 0.93 | 2714.3 |
| seqdict / seqset / kv (eco/system) | seqdict-iterate | 278 | 469 | 464 | 1.67 | 1.71 | 1.69 | 3601.8 |
| seqdict / seqset / kv (eco/system) | seqdict-small | 163 | 88 | 88 | 0.54 | 0.59 | 0.54 | 1229.6 |
| seqdict / seqset / kv (eco/system) | seqdict-equality | 257 | 507 | 507 | 1.97 | 1.91 | 1.97 | 2799.5 |
| seqdict / seqset / kv (eco/system) | seqdict-algebra | 127 | 141 | 119 | 0.94 | 0.94 | 1.11 | 2733.4 |
| seqdict / seqset / kv (eco/system) | seqset-distinct | 117 | 107 | 108 | 0.92 | 0.88 | 0.91 | 2727.2 |
| seqdict / seqset / kv (eco/system) | seqset-algebra | 111 | 125 | 121 | 1.09 | 1.09 | 1.13 | 971.9 |
| seqdict / seqset / kv (eco/system) | seqdict-union-small | 297 | 247 | 230 | 0.77 | 0.78 | 0.83 | 3601.2 |
| seqdict / seqset / kv (eco/system) | seqset-union-small | 278 | 232 | 229 | 0.82 | 0.82 | 0.83 | 2761 |
| seqdict / seqset / kv (eco/system) | seqdict-longkey | 347 | 189 | 192 | 0.55 | 0.57 | 0.54 | 2750.9 |
| seqdict / seqset / kv (eco/system) | seqdict-longkey-reuse | 340 | 198 | 196 | 0.58 | 0.60 | 0.58 | 2773.6 |
| seqdict / seqset / kv (eco/system) | seqdict-intern | 252 | 325 | 324 | 1.29 | 1.27 | 1.29 | 504.3 |
| seqdict / seqset / kv (eco/system) | seqdict-prefixkey | 111 | 68 | 61 | 0.55 | 0.55 | 0.61 | 1049.6 |
| seqdict / seqset / kv (eco/system) | seqdict-prefixkey-fresh | 104 | 97 | 86 | 0.83 | 0.83 | 0.93 | 2720.1 |
| seqdict / seqset / kv (eco/system) | seqdict-collide | 97 | 65 | 45 | 0.46 | 0.58 | 0.67 | 2974.9 |
| seqdict / seqset / kv (eco/system) | seqdict-multi-lookup | 161 | 135 | 139 | 0.86 | 0.81 | 0.84 | 2600.5 |
| seqdict / seqset / kv (eco/system) | seqdict-built-keys | 135 | 193 | 154 | 1.14 | 1.20 | 1.43 | 2900.1 |
| seqdict / seqset / kv (eco/system) | kv-int | 138 | 123 | 109 | 0.79 | 0.80 | 0.89 | 2753.7 |
| seqdict / seqset / kv (eco/system) | kv-string | 130 | 108 | 105 | 0.81 | 0.82 | 0.83 | 2790.2 |
| seqdict / seqset / kv (eco/system) | kv-tuple | 146 | 124 | 108 | 0.74 | 0.77 | 0.85 | 2771.6 |
| seqdict / seqset / kv (eco/system) | kv-custom | 122 | 104 | 99 | 0.81 | 0.83 | 0.85 | 2768.6 |
| seqdict / seqset / kv (eco/system) | kv-churn | 138 | 105 | 106 | 0.77 | 0.80 | 0.76 | 1274.7 |
| seqdict / seqset / kv (eco/system) | kv-update | 154 | 154 | 140 | 0.91 | 0.94 | 1.00 | 2731.5 |
| seqdict / seqset / kv (eco/system) | kv-intern | 243 | 325 | 318 | 1.31 | 1.25 | 1.34 | 526.3 |
| seqdict / seqset / kv (eco/system) | kv-map-fold | 88 | 111 | 109 | 1.24 | 1.29 | 1.26 | 2754 |
| seqdict / seqset / kv (eco/system) | seqdict-structkeys | 98 | 96 | 95 | 0.97 | 1.08 | 0.98 | 371.4 |
| seqdict / seqset / kv (eco/system) | seqset-prefixkey-rounds | 146 | 153 | 144 | 0.99 | 0.99 | 1.05 | 998.7 |
| hashing / hash-consing (eco/system) | hashcons-plain | 117 | 125 | 130 | 1.11 | 1.01 | 1.07 | 2717.4 |
| hashing / hash-consing (eco/system) | hashcons-hashed | 117 | 85 | 82 | 0.70 | 0.92 | 0.73 | 2723.5 |
| hashing / hash-consing (eco/system) | hasheddict-structkeys | 137 | 177 | 160 | 1.17 | 1.17 | 1.29 | 2385.3 |
| hashing / hash-consing (eco/system) | traverse-plain | 148 | 163 | 160 | 1.08 | 1.01 | 1.10 | 84.5 |
| hashing / hash-consing (eco/system) | traverse-hashed | 148 | 269 | 258 | 1.74 | 1.85 | 1.82 | 90.7 |
| hashing / hash-consing (eco/system) | hashed-build | 136 | 207 | 218 | 1.60 | 1.52 | 1.52 | 927.9 |
| hashing / hash-consing (eco/system) | hashed-spine | 69 | 33 | 39 | 0.57 | 0.85 | 0.48 | 2232.5 |
