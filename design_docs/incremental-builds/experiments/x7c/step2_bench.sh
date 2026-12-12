#!/bin/bash
# Step 2a: native benchmarks under each settle mode; interleaved timing runs, each under the heavy lock.
set -u
export ECO_HOME=/tmp/x7k/eco-home CCACHE_DIR=/tmp/x7k/ccache
X=/tmp/x7k/variants/x7c/bin/eco
OUT=/tmp/x7k/x7c/step2; mkdir -p $OUT
REPS=${REPS:-5}
for m in global spanTop off; do
  A=/tmp/x7k/apps/x7c-native-$m
  rm -rf $A; mkdir -p $A; cp -a /tmp/x7k/repo/examples/benchmarks/. $A/
  (cd $A && ECO_EXP_SETTLE=$m flock /tmp/x7k/heavy.lock /usr/bin/time -v -o $OUT/build-$m.time $X make src/Bench.elm --output=bench > $OUT/build-$m.log 2>&1) || { echo build $m failed; tail $OUT/build-$m.log; exit 1; }
  cp $A/bench $OUT/bench-$m
  rm -rf $A/eco-stuff
done
sha256sum $OUT/bench-* > $OUT/sha.txt
for r in $(seq 1 $REPS); do
  for m in global spanTop off; do
    flock /tmp/x7k/heavy.lock $OUT/bench-$m --native-sizes --json --warmup 1 --runs 5 > $OUT/run-$m-$r.json 2> $OUT/run-$m-$r.err
    echo "rep $r $m exit=$?"
  done
done
