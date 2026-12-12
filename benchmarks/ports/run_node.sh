#!/bin/bash
# Builds src/PortBench.elm as a Node addon and runs bench_node.js on each JSON-able workload.
#   benchmarks/ports/run_node.sh [out-dir]
set -eu
ROOT=/work
OUT=${1:-/tmp/eco-port-bench-node}
BUILD=$ROOT/build
export GUIDA_JS_PATH=$BUILD/compiler/build-xhr/bin/guida.js
ulimit -c 0
rm -rf "$OUT"; mkdir -p "$OUT/proj"
cp -R "$ROOT/benchmarks/ports/elm.json" "$ROOT/benchmarks/ports/src" "$OUT/proj/"
( cd "$OUT/proj" && { ulimit -s unlimited 2>/dev/null || true; } \
  && node --stack-size=500000 "$ROOT/compiler/bin/index.js" make src/PortBench.elm --optimize --output="$OUT/bench.mlir" ) \
  > "$OUT/build.log" 2>&1 || { tail -30 "$OUT/build.log"; exit 1; }
"$BUILD/runtime/src/codegen/eco-boot-native" "$OUT/bench.mlir" -o "$OUT/bench.node" >> "$OUT/build.log" 2>&1 \
  || { tail -30 "$OUT/build.log"; exit 1; }
for spec in "rows 20" "doc 2000" "ascii 200" "unicode 200" "dag 5"; do
    set -- $spec
    timeout 600 node "$ROOT/benchmarks/ports/bench_node.js" "$OUT/bench.js" "$1" "$2" || echo "$1 node FAILED"
done
