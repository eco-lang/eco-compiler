#!/usr/bin/env bash
# RA-shapes section 4: layout statistics over the JVM corpus and the compiler's own MLIR.
# Usage: run-stats.sh [OUTDIR]  (default /tmp/jvm3/ra/out)
# The corpus already holds each program's text dump (<Test>.ecoc.mlir, identical to
# `ecoc --emit=mlir <Test>.mlir`); the compiler's bytecode is dumped here with ecoc.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="${BUILD:-/work/build}"
OUT="${1:-/tmp/jvm3/ra/out}"
mkdir -p "$OUT"
"$BUILD/runtime/src/codegen/ecoc" --emit=mlir "$BUILD/compiler/build-jvm/bin/eco-compiler-jvm.mlir" 2> "$OUT/compiler.ecoc.mlir" > /dev/null
ls "$BUILD"/test-jvm/corpus/jvm/*/*.ecoc.mlir > "$OUT/corpus-list.txt"
python3 -I "$HERE/shape_stats.py" "$OUT/compiler" "$OUT/compiler.ecoc.mlir"
JOBS="${JOBS:-6}" python3 -I "$HERE/shape_stats.py" "$OUT/corpus" --list "$OUT/corpus-list.txt"
python3 -I "$HERE/box_users.py" "$OUT/compiler.ecoc.mlir" > "$OUT/box-users-compiler.txt"
python3 -I "$HERE/box_users.py" $(cat "$OUT/corpus-list.txt") > "$OUT/box-users-corpus.txt"
python3 -I "$HERE/java_inventory.py" /work/jvm "$OUT"
