#!/bin/bash
# Step 2b: build the pristine compiler with the x7c compiler in global vs spanTop settle mode,
# then time each resulting eco self-compiling the pristine source (cold, interleaved).
set -u
export ECO_HOME=/tmp/x7k/eco-home CCACHE_DIR=/tmp/x7k/ccache
OUT=/tmp/x7k/x7c/step2; mkdir -p $OUT
for m in global spanTop; do
  ECO_BUILD_COMPILER=/tmp/x7k/variants/x7c/bin/eco ECO_EXP_SETTLE=$m /tmp/x7k/bin/build-eco.sh built-$m /tmp/x7k/x7c/edits/base || exit 1
  /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect /tmp/x7k/variants/built-$m/bin/eco.mlir -o $OUT/eco-built-$m.txt
  rm -f /tmp/x7k/variants/built-$m/bin/eco.o
done
python3 /tmp/x7k/x7c/scripts/mlir_funcs.py $OUT/eco-built-global.txt $OUT/eco-built-spanTop.txt --modules /tmp/x7k/x7c/self-modules.txt --json $OUT/eco-built-cmp.json > $OUT/eco-built-cmp.txt
for r in 1 2 3; do
  for m in global spanTop; do
    /tmp/x7k/bin/compile-self.sh /tmp/x7k/variants/built-$m/bin/eco ecotime-$m-$r cold /tmp/x7k/x7c/edits/base
    cp /tmp/x7k/runs/ecotime-$m-$r/time.txt $OUT/ecotime-$m-$r.time
    cmp -s /tmp/x7k/runs/ecotime-$m-$r/bin/out.mlir /tmp/x7k/runs/x7c-global/bin/out.mlir && echo "  output == x7c-global self-compile" || echo "  output DIFFERS from x7c-global"
    rm -rf /tmp/x7k/runs/ecotime-$m-$r/eco-stuff /tmp/x7k/runs/ecotime-$m-$r/bin/out.mlir
  done
done
