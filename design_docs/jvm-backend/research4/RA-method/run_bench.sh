#!/bin/bash
# Runs every pattern x lowering x pollution configuration in its own JVM, FORKS times.
# usage: run_bench.sh JDK_BIN OUTFILE [FORKS] [filter-regex]
set -e
J=$1; OUT=$2; FORKS=${3:-3}; FILTER=${4:-.}
HERE=$(cd "$(dirname "$0")" && pwd)
B=${BENCH_CLASSES:-/tmp/jvm4/ra/bc}
mkdir -p "$B"
(cd "$HERE/bench" && python3 gen_targets.py && "$J/javac" -d "$B" *.java)
CFG=()
for p in 1 2 8; do for v in L0 L1 L2 L3 L4 L5; do CFG+=("P1 $v $p"); done; done; CFG+=("P1 D 1")
for s in 1 2 3 4; do for v in D L0 L1 L1s L2 L3 L4; do CFG+=("P3 $v $s"); done; done
for p in 1 8; do for v in L0 L1poly L1typed L2poly L2typed L3typed L4poly L4typed; do CFG+=("P4 $v $p"); done; done; CFG+=("P4 D 1")
for p in 1 2 8; do for v in L0 L1 L2 L3 L4 L5; do CFG+=("P5 $v $p"); done; done
for p in 1 2; do for v in D L0 L1 L4; do CFG+=("P6 $v $p"); done; done
for v in D L0 L1 L2 L3 L4; do CFG+=("P7 $v 1"); done
for v in D L0 L1poly L1typed L4poly L4typed; do CFG+=("P8 $v 1"); done
for p in 1 2 8; do for v in L0 L1 L2 L3 L4 L4z L5; do CFG+=("P9 $v $p"); done; done; CFG+=("P9 D 1")
: > "$OUT"
for f in $(seq 1 "$FORKS"); do
  for c in "${CFG[@]}"; do
    [[ "$c" =~ $FILTER ]] || continue
    "$J/java" -Xms1g -Xmx1g -cp "$B" Bench $c 2500 300 8 >> "$OUT" 2>&1 || echo "FAIL $c" >> "$OUT"
  done
done
