#!/bin/bash
# Builds and runs the port benchmark (plans/native-port-values.md, step 0 and step 7).
#
#   benchmarks/ports/run.sh <host.cpp> [out-dir]
#
# Compiles src/PortBench.elm with the Stage 1 compiler and lowers it with eco-boot-native, as
# test/embed/run-node-addon-tests.sh does, links <host.cpp> against it, then runs every workload once
# in each mode (MODES, default "echo rebuild"; host_values.cpp also takes "direct" and "share"). One process per
# workload.
# Prints one result line per run.
set -eu
ROOT=/work
HOST=${1:?usage: run.sh <host.cpp> [out-dir]}
OUT=${2:-/tmp/eco-port-bench}
BUILD=$ROOT/build
BOOT=$BUILD/runtime/src/codegen/eco-boot-native
export GUIDA_JS_PATH=$BUILD/compiler/build-xhr/bin/guida.js
ulimit -c 0
rm -rf "$OUT"; mkdir -p "$OUT/proj"
cp -R "$ROOT/benchmarks/ports/elm.json" "$ROOT/benchmarks/ports/src" "$OUT/proj/"
( cd "$OUT/proj" && { ulimit -s unlimited 2>/dev/null || true; } \
  && node --stack-size=500000 "$ROOT/compiler/bin/index.js" make src/PortBench.elm --optimize --output="$OUT/bench.mlir" ) \
  > "$OUT/build.log" 2>&1 || { tail -30 "$OUT/build.log"; exit 1; }
"$BOOT" "$OUT/bench.mlir" -o "$OUT/libbench.so" >> "$OUT/build.log" 2>&1 || { tail -30 "$OUT/build.log"; exit 1; }
c++ -std=c++20 -O2 -Wall -Wextra -I"$ROOT/runtime/include" "$HOST" -L"$OUT" -l:libbench.so -lm \
    -Wl,-rpath,"$OUT" -o "$OUT/host" >> "$OUT/build.log" 2>&1 || { tail -30 "$OUT/build.log"; exit 1; }
for spec in "rows 20" "doc 2000" "ascii 200" "unicode 200" "blob 20" "dag 20"; do
    set -- $spec
    for mode in ${MODES:-echo rebuild}; do
        timeout 600 "$OUT/host" "$1" "$mode" "$2" || echo "$1 $mode FAILED"
    done
done
