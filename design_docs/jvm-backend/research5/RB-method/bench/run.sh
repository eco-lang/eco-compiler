#!/bin/sh
# Runs every candidate in its own JVM, mono and mixed profiles; TSV rows: cand/mode bench median min max bytes/op.
cd "$(dirname "$0")"
J=/work/build/toolchain/jdk/bin/java
OPTS="-Xms2g -Xmx2g ${EXTRA:-}"
for x in A B C J; do
  for m in mono mixed; do
    $J $OPTS -cp classes Bench$x $m ${ONLY:-all}
  done
done
