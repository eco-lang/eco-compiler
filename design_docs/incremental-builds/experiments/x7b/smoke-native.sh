#!/bin/bash
# Smoke test of the native instrumented eco (/tmp/x7k/variants/x7b/bin/eco, built by
# /tmp/x7k/bin/build-eco.sh x7b /tmp/x7k/src-x7b) against the unmodified variant
# base: benchmarks, the X7 counterexample and the x7b-keyowner input, each compiled
# cold by base, by x7b with the census off, and by x7b with it on; the three MLIR
# files must be byte-identical. Then runs the analysis on each census.
set -u
B=/tmp/x7k/variants/base/bin/eco; X=/tmp/x7k/variants/x7b/bin/eco; O=/tmp/x7k/instr-runs
PK=$(ls -d /tmp/x7k/eco-home/*/packages | tail -1)
for app in bench:/tmp/x7k/repo/examples/benchmarks:src/Bench.elm \
           x7:/tmp/x7k/inputs/x7-counterexample:src/X7CtorOwnerTest.elm \
           ko:/tmp/x7k/inputs/x7b-keyowner:src/KeyOwnerTest.elm; do
  n=${app%%:*}; rest=${app#*:}; d=${rest%%:*}; e=${rest#*:}
  /tmp/x7k/bin/compile-app.sh $B x7b-$n-base cold $d $e
  /tmp/x7k/bin/compile-app.sh $X x7b-$n-off cold $d $e
  ECO_INC_OWNER_CENSUS=$O/native-$n.jsonl /tmp/x7k/bin/compile-app.sh $X x7b-$n-on cold $d $e
  if cmp -s /tmp/x7k/apps/x7b-$n-base/out.mlir /tmp/x7k/apps/x7b-$n-off/out.mlir \
     && cmp -s /tmp/x7k/apps/x7b-$n-off/out.mlir /tmp/x7k/apps/x7b-$n-on/out.mlir; then
    echo "$n: MLIR base == census-off == census-on"
  else
    echo "$n: MLIR DIFFERS"
  fi
  python3 -I /tmp/x7k/analysis/analyze.py $O/native-$n.jsonl --eco-home "$PK" > $O/native-$n.report.txt 2>&1
  echo "$n: analysis exit=$? -> $O/native-$n.report.txt"
done
