#!/bin/bash
# jfr.sh <workload=size> <out.jfr>
J=/work/build/toolchain/jdk/bin
$J/java --enable-native-access=ALL-UNNAMED -XX:StartFlightRecording=settings=profile -cp /tmp/jvm6/R1/bin/bench.jar eco.program.Main --json --warmup 0 --runs 400 $1 >/dev/null 2>&1 &
pid=$!
sleep 12
$J/jcmd $pid JFR.dump filename=$2 >/dev/null
kill $pid
wait $pid 2>/dev/null
