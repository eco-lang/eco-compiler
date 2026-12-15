#!/bin/bash
# runab.sh WARM RUNS workload... : native, jvm original, jvm R3-patched (median ms)
cd /tmp/jvm6/R3/proj/build
J=/work/build/toolchain/jdk/bin/java
W=$1; R=$2; shift 2
med() { grep -o '"medianMs": [0-9]*' | grep -o '[0-9]*$'; }
for w in "$@"; do
  n=$(./bench --json --warmup $W --runs $R $w 2>/dev/null | med)
  o=$($J --enable-native-access=ALL-UNNAMED -cp bench.jar eco.program.Main --json --warmup $W --runs $R $w 2>/dev/null | med)
  p=$($J --enable-native-access=ALL-UNNAMED -cp /tmp/jvm6/R3/patch/classes:bench.jar eco.program.Main --json --warmup $W --runs $R $w 2>/dev/null | med)
  echo "$w native=$n jvm=$o jvm-r3=$p"
done
