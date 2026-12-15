#!/bin/bash
# runall.sh TAG WARM RUNS workload... : median ms per config, one process per workload and config.
# Configs: native; orig (bench.jar as built); tax (getfield->tail() rewrite, prototype runtime, -Dr4.off: no
# chunk is ever made); chunk (rewrite + List.range redirected + prototype: range/take/append/reverse make
# chunks); memo (chunk, views memoise their tail); share (chunk, take of a run prefix shares the backing).
cd /tmp/jvm6/R4
J=/work/build/toolchain/jdk/bin/java
B=/tmp/jvm6/R3/proj/build
TAG=$1; W=$2; R=$3; shift 3
med() { python3 -c "import json,sys;t=sys.stdin.read();w=json.JSONDecoder().raw_decode(t[t.index('{'):])[0]['workloads'][0];print(w['medianMs'] if w['ok'] else 'FAIL')" 2>/dev/null || echo ERR; }
jr() { $J --enable-native-access=ALL-UNNAMED "$@" eco.program.Main --json --warmup $W --runs $R $w 2>/dev/null | med; }
for w in "$@"; do
  n=$($B/bench --json --warmup $W --runs $R $w 2>/dev/null | med)
  o=$(jr -cp $B/bench.jar)
  t=$(jr -Dr4.off=true -cp proto/classes:bench-rw.jar)
  c=$(jr -cp proto/classes:bench-rw-range.jar)
  m=$(jr -Dr4.memo=true -cp proto/classes:bench-rw-range.jar)
  s=$(jr -Dr4.share=true -cp proto/classes:bench-rw-range.jar)
  echo "$w native=$n orig=$o tax=$t chunk=$c memo=$m share=$s"
done | tee res/$TAG.txt
