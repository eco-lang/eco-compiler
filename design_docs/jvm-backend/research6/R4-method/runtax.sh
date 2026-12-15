#!/bin/bash
# runtax.sh TAG N workload... : N interleaved rounds of orig / tax / chunk, one process each, steady 10:11.
cd /tmp/jvm6/R4
J=/work/build/toolchain/jdk/bin/java
B=/tmp/jvm6/R4/proj/build
TAG=$1; N=$2; shift 2
med() { python3 -c "import json,sys;t=sys.stdin.read();w=json.JSONDecoder().raw_decode(t[t.index('{'):])[0]['workloads'][0];print(w['medianMs'] if w['ok'] else 'FAIL')" 2>/dev/null || echo ERR; }
jr() { $J --enable-native-access=ALL-UNNAMED "$@" eco.program.Main --json --warmup 10 --runs 11 $w 2>/dev/null | med; }
for i in $(seq $N); do for w in "$@"; do
  o=$(jr -cp $B/bench.jar); t=$(jr -Dr4.off=true -cp proto/classes:probe-rw.jar); c=$(jr -cp proto/classes:probe-rw-range.jar)
  echo "$i $w orig=$o tax=$t chunk=$c"
done; done | tee res/$TAG.txt
