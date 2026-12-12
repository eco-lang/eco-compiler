#!/bin/bash
# Step 1: ablation self-compiles + benchmarks MLIR, each mode; text MLIR via mlir-opt.
set -u
export ECO_HOME=/tmp/x7k/eco-home
X=/tmp/x7k/variants/x7c/bin/eco
B=/tmp/x7k/variants/base/bin/eco
SUBJ=/tmp/x7k/x7c/edits/base
OUT=/tmp/x7k/x7c/step1; mkdir -p $OUT
totext() { /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect "$1" -o "$2"; }
run_self() { # exe tag mode
  local exe=$1 tag=$2 mode=$3
  ECO_EXP_SETTLE=$mode /tmp/x7k/bin/compile-self.sh $exe x7c-$tag cold $SUBJ
  cp /tmp/x7k/runs/x7c-$tag/time.txt $OUT/self-$tag.time
  totext /tmp/x7k/runs/x7c-$tag/bin/out.mlir $OUT/self-$tag.txt
}
run_app() {
  local exe=$1 tag=$2 mode=$3
  ECO_EXP_SETTLE=$mode /tmp/x7k/bin/compile-app.sh $exe x7c-$tag cold
  cp /tmp/x7k/apps/x7c-$tag/time.txt $OUT/bench-$tag.time
  totext /tmp/x7k/apps/x7c-$tag/out.mlir $OUT/bench-$tag.txt
}
for m in global spanTop off; do run_app $X $m $m; done
run_app $X global2 global
run_app $B base ""
run_self $X global global
run_self $X global2 global
run_self $X spanTop spanTop
run_self $X off off
run_self $B base ""
ls -la $OUT
