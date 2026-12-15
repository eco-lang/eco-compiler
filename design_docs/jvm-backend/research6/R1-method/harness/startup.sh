J=/work/build/toolchain/jdk/bin/java
cd /tmp/jvm6/R1/h
for rep in 1 2 3; do
  $J --add-modules jdk.incubator.vector -cp vclasses:classes:/tmp/jvm6/R1/bin/bench.jar eco.runtime.R1Cold vec 2>/dev/null
  $J -cp vclasses:classes:/tmp/jvm6/R1/bin/bench.jar eco.runtime.R1Cold cur
done
# process wall time of a trivial workload with and without the module flag (11 each)
for flag in "" "--add-modules jdk.incubator.vector"; do
  ts=()
  for k in $(seq 11); do
    s=$(date +%s%N); $J $flag --enable-native-access=ALL-UNNAMED -cp /tmp/jvm6/R1/bin/bench.jar eco.program.Main --json --warmup 0 --runs 1 fib=1 >/dev/null 2>&1; e=$(date +%s%N)
    ts+=($(( (e-s)/1000000 )))
  done
  echo "startup flag='$flag' ms: $(printf '%s\n' "${ts[@]}" | sort -n | tr '\n' ' ')"
done
