#!/bin/bash
# runcp.sh WARM RUNS REPS workload "label=cpprefix"... : median ms per classpath prefix, REPS processes each
cd /tmp/jvm6/R3/proj/build
J=/work/build/toolchain/jdk/bin/java
W=$1; R=$2; N=$3; WL=$4; shift 4
med() { grep -o '"medianMs": [0-9]*' | grep -o '[0-9]*$'; }
for lc in "$@"; do
  l=${lc%%=*}; c=${lc#*=}
  s=""
  for i in $(seq $N); do s="$s $($J --enable-native-access=ALL-UNNAMED -cp $c$([ -n "$c" ] && echo :)bench.jar eco.program.Main --json --warmup $W --runs $R $WL 2>/dev/null | med)"; done
  echo "$WL $l:$s"
done
