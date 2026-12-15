#!/usr/bin/env bash
J=/work/build/toolchain/jdk/bin/java; R2=/tmp/jvm6/R2; B=/tmp/jvm5/bench/suite/build/bench.jar
W=${W:-15}; R=${R:-10}
one() { local name=$1 cp=$2 w=$3; shift 3; printf '%-12s ' "$name"; $J "$@" --enable-native-access=ALL-UNNAMED -cp $cp eco.program.Main $w --warmup $W --runs $R 2>&1 | grep -E "^${w%%=*} "; }
for i in 1 2 3; do
  one baseline $B base64=770000
  one jvmc-fused $R2/proto/cls-span:$R2/jars/bench-f.jar base64=770000
done
for i in 1 2; do
  for w in bytes-frame=15000 bytes-frame-prefixed=15000; do
    one jvmc-fused $R2/proto/cls-span:$R2/jars/bench-f.jar $w
    one fused-tuned $R2/proto/cls-fused:$B $w -Dr2.mode=1
    one kernel-fast $R2/proto/cls-kernel:$B $w
  done
done
echo "== native (one process per workload)"
for w in bytes-frame=15000 bytes-frame-prefixed=15000 utf8-bytes=1300000 adler32=1800000 base64=770000; do printf '%-12s ' native; /tmp/jvm5/bench/suite/build/bench $w --warmup 15 --runs 10 2>&1 | grep -E "^${w%%=*} "; done
