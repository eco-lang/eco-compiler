#!/bin/bash
# Verify the spanTop gate: census dump in spanTop mode; rows the global re-run writes but the real
# (gated) pass did not ("sane"=0) must be exactly the owner-spanning written rows.
set -u
export ECO_HOME=/tmp/x7k/eco-home
X=/tmp/x7k/variants/x7c/bin/eco
OUT=/tmp/x7k/x7c/gatecheck; mkdir -p $OUT
for m in spanTop global; do
  ECO_EXP_SETTLE=$m ECO_INC_OWNER_CENSUS=$OUT/bench-$m.jsonl /tmp/x7k/bin/compile-app.sh $X x7c-gc-$m cold
  cp /tmp/x7k/apps/x7c-gc-$m/out.mlir $OUT/bench-$m.mlir
done
ECO_EXP_SETTLE=spanTop ECO_INC_OWNER_CENSUS=$OUT/self-spanTop.jsonl /tmp/x7k/bin/compile-self.sh $X x7c-gc-self cold /tmp/x7k/x7c/edits/base
cp /tmp/x7k/runs/x7c-gc-self/bin/out.mlir $OUT/self-spanTop-census.mlir
rm -rf /tmp/x7k/runs/x7c-gc-self/eco-stuff
