#!/bin/bash
# Re-runs every RA experiment. JDK: a JDK 27 bin dir (e.g. /work/build/toolchain/jdk/bin, or a private
# unpack of build/toolchain/cache/OpenJDK27U-jdk_x64_linux_hotspot_27.0.1.1_4.tar.gz). Scratch in /tmp/jvm4/ra.
# Expect ~45 min on a 12-core box (the benchmark matrix is ~370 JVM runs of ~6 s).
set -e
J=${1:?usage: run-all.sh JDK_BIN}; HERE=$(cd "$(dirname "$0")" && pwd); W=/tmp/jvm4/ra; mkdir -p $W
# Part 1: javac lowering of closures (javap) and the LambdaMetafactory proxy classes
mkdir -p $W/p1 && "$J/javac" -d $W/p1 "$HERE/part1/Lambdas.java" && "$J/java" -cp $W/p1 Lambdas
"$J/javap" -v -p -c -cp $W/p1 Lambdas | grep -v LineNumber > "$HERE/part1/Lambdas.javap.txt"
(cd $W/p1 && rm -rf DUMP_LAMBDA_PROXY_CLASS_FILES && "$J/java" -Djdk.invoke.LambdaMetafactory.dumpProxyClassFiles=true -cp . Lambdas >/dev/null && for f in DUMP_LAMBDA_PROXY_CLASS_FILES/*; do "$J/javap" -p -c "$f"; done)
# Start-up: N closure targets created+called once; direct / Eco today / AOT class / indy; plain, AppCDS, AOT cache
"$HERE/startup/build.sh" "$J" $W/su 1 100 1000 10000 20000
python3 "$HERE/startup/run.py" "$J/java" $W/su 5 1 100 1000 10000 20000 | tee "$HERE/results-startup.md"
# Part 2: the pattern x lowering matrix (3 forks), then the extra MethodHandle-path and L6 runs
BENCH_CLASSES=$W/bc "$HERE/run_bench.sh" "$J" $W/results.txt 3
cp $W/results.txt "$HERE/results-raw.txt"; python3 "$HERE/summarize.py" "$HERE/results-raw.txt" > "$HERE/results-summary.md"
: > $W/extra.txt
for f in 1 2; do
  for v in direct sfinal field spreader iwa bind mcs iface; do for p in 1 8; do "$J/java" -Xms1g -Xmx1g -Dpollute=0 -cp $W/bc Bench PM $v $p 2000 300 6 >> $W/extra.txt; done; done
  for p in 1 2 8; do "$J/java" -Xms1g -Xmx1g -cp $W/bc Bench P1 L6 $p 2500 300 8 >> $W/extra.txt; "$J/java" -Xms1g -Xmx1g -cp $W/bc Bench P5 L6 $p 2500 300 8 >> $W/extra.txt; done
done
cp $W/extra.txt "$HERE/results-extra-raw.txt"; python3 "$HERE/summarize.py" $W/extra.txt > "$HERE/results-extra-summary.md"
# Stack depth through closures (constraint 10)
for v in D L0 L1 L4; do "$J/java" -Xss1m -cp $W/bc StackDepth $v; done
# JIT decisions, e.g.:  BENCH_CLASSES=$W/bc ./jit.sh $J P1 L1 8 map1   (logs in $W/jit-*.log)
# Closure targets a real compile creates (needs eco-compiler.jar, eco-runtime.jar, guida.js in a dir):
#   ./count-closure-targets.sh $J <jardir> $W/count-run
