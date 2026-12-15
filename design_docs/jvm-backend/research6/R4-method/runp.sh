#!/bin/bash
# runp.sh TAG WARM RUNS workload... : the R4 probes (proj/build): native, orig, tax (rewrite + prototype,
# no chunks made), chunk (stage 1: producers make chunks, generated loops walk through tail()), tagfirst
# (chunk + Rt.getTag testing Cons first).
cd /tmp/jvm6/R4
J=/work/build/toolchain/jdk/bin/java
B=/tmp/jvm6/R4/proj/build
TAG=$1; W=$2; R=$3; shift 3
med() { python3 -c "import json,sys;t=sys.stdin.read();w=json.JSONDecoder().raw_decode(t[t.index('{'):])[0]['workloads'][0];print(w['medianMs'] if w['ok'] else 'FAIL')" 2>/dev/null || echo ERR; }
jr() { $J --enable-native-access=ALL-UNNAMED "$@" eco.program.Main --json --warmup $W --runs $R $w 2>/dev/null | med; }
for w in "$@"; do
  n=$($B/bench --json --warmup $W --runs $R $w 2>/dev/null | med)
  o=$(jr -cp $B/bench.jar)
  t=$(jr -Dr4.off=true -cp proto/classes:probe-rw.jar)
  c=$(jr -cp proto/classes:probe-rw-range.jar)
  g=$(jr -Dr4.tagfirst=true -cp proto-tag/classes:probe-rw-range.jar)
  echo "$w native=$n orig=$o tax=$t chunk=$c tagfirst=$g"
done | tee res/$TAG.txt
