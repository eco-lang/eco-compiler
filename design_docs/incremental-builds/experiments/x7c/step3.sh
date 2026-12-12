#!/bin/bash
# Step 3: census self-compiles (global settle mode) of the pristine source and each edit.
set -u
export ECO_HOME=/tmp/x7k/eco-home
X=/tmp/x7k/variants/x7c/bin/eco
OUT=/tmp/x7k/x7c/step3; mkdir -p $OUT
for e in "$@"; do
  src=/tmp/x7k/x7c/edits/$e; [ "$e" = base2 ] && src=/tmp/x7k/x7c/edits/base
  ECO_INC_OWNER_CENSUS=$OUT/$e.jsonl /tmp/x7k/bin/compile-self.sh $X x7c-cen-$e cold $src
  cp /tmp/x7k/runs/x7c-cen-$e/time.txt $OUT/$e.time
  grep "^\[\"sx\|^\[\"sr\"\|^\[\"meta\"" $OUT/$e.jsonl > $OUT/$e.small.jsonl
  /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect /tmp/x7k/runs/x7c-cen-$e/bin/out.mlir -o $OUT/$e.txt
  rm -rf /tmp/x7k/runs/x7c-cen-$e/eco-stuff
  # same edit with the settles off (MLIR only): dirty(global) - dirty(off) = settle-induced
  ECO_EXP_SETTLE=off /tmp/x7k/bin/compile-self.sh $X x7c-off-$e cold $src
  cp /tmp/x7k/runs/x7c-off-$e/time.txt $OUT/$e.off.time
  /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect /tmp/x7k/runs/x7c-off-$e/bin/out.mlir -o $OUT/$e.off.txt
  rm -rf /tmp/x7k/runs/x7c-off-$e/eco-stuff
done
