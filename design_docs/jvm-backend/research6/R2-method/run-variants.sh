#!/usr/bin/env bash
# One java process per (variant, workload); steady warm-up 10 / runs 10; prints the bench row.
J=/work/build/toolchain/jdk/bin/java; P=/tmp/jvm6/R2/proto; B=/tmp/jvm5/bench/suite/build/bench.jar
W=${W:-10}; R=${R:-10}
run() { local name=$1; shift; for w in bytes-frame bytes-frame-prefixed; do
  printf '%-14s ' "$name"; $J "$@" --enable-native-access=ALL-UNNAMED eco.program.Main $w=15000 --warmup $W --runs $R 2>&1 | grep -E "^$w "; done; }
run baseline -cp $B
run kernel-fast -cp $P/cls-kernel:$B
run fused-lit -Dr2.mode=0 -cp $P/cls-fused:$B
run fused-tuned -Dr2.mode=1 -cp $P/cls-fused:$B
run fused-shift -Dr2.mode=2 -cp $P/cls-fused:$B
