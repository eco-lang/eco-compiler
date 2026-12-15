#!/bin/bash
# rungc.sh JAR CP_PREFIX WARM RUNS WORKLOAD : JVM option sets, per-run samples
cd /tmp/jvm6/R3/proj/build2
J=/work/build/toolchain/jdk/bin/java
JAR=$1; PRE=$2; W=$3; R=$4; WL=$5
for opts in "" "-XX:+UseSerialGC" "-XX:+UseParallelGC" "-XX:ParallelGCThreads=1" "-Xmn1g" "-Xms4g -Xmx4g" "-XX:+UseSerialGC -Xmn1g"; do
  out=$($J --enable-native-access=ALL-UNNAMED $opts -Xlog:gc:file=/tmp/jvm6/R3/gc.log -cp $PRE$JAR eco.program.Main --json --warmup $W --runs $R $WL 2>/dev/null | tr -d '\n ' | grep -oE '"medianMs":[0-9.]+,"samplesMs":\[[0-9,]*\]')
  ngc=$(grep -c "Pause" /tmp/jvm6/R3/gc.log)
  echo "[$opts] $out gcs=$ngc"
done
