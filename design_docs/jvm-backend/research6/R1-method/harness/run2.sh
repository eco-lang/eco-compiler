#!/bin/bash
# usage: run.sh <label> <warmup> <runs> [extra classpath prefix] [java opts...]
label=$1; W=$2; R=$3; CPP=$4; shift 4
J=/work/build/toolchain/jdk/bin/java
WL=${WL:-"string-search-contains-flat=620 string-search-contains-utf8=1100 string-search-contains-rope=970 string-search-indexes-flat=600 string-search-indexes-utf8=1100 string-search-indexes-rope=600 string-eq-prefix=5500"}
for w in $WL; do
  if [ "$label" = native ]; then
    out=$(/tmp/jvm6/R1/bin/bench --json --warmup $W --runs $R $w 2>/dev/null)
  else
    out=$($J --enable-native-access=ALL-UNNAMED "$@" -cp ${CPP}/tmp/jvm6/R1/bin/bench.jar eco.program.Main --json --warmup $W --runs $R $w 2>/dev/null)
  fi
  echo "$out" | python3 -c 'import json,sys; t=sys.stdin.read(); d=json.JSONDecoder().raw_decode(t)[0]; x=d["workloads"][0]; print(x["name"], x["ok"], x["medianMs"], x["fastestMs"])'
done
