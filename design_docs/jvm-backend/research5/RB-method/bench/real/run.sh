#!/bin/sh
# Compiles EStrBench against a classes dir holding eco.runtime (default: the agent scratch build,
# or pass CP=/work/build/jvm/eco-runtime.jar once EStr is in the jar), then runs mono and mixed,
# each in its own JVM (RB §B: -Xms2g -Xmx2g, default G1). Output: TSV rows on stdout.
set -e
cd "$(dirname "$0")"
J=/work/build/toolchain/jdk/bin
CP=${CP:-/tmp/jvm5/p01/classes}
OUT=${OUT:-/tmp/jvm5/p01/bench-classes}
rm -rf "$OUT"; mkdir -p "$OUT"
$J/javac --release 27 -Xlint:all -Werror -cp "$CP" -d "$OUT" EStrBench.java
for m in mono mixed; do
  for rep in ${REPS:-1}; do
    $J/java -Xms2g -Xmx2g ${EXTRA:-} -cp "$OUT:$CP" EStrBench $m ${ONLY:-all}
  done
done
