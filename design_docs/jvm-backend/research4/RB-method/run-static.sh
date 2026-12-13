#!/usr/bin/env bash
# RB-boxing static census (re-runnable after the phase).
# Usage: run-static.sh CORPUS_DIR M1_JVM_MLIR[:M1_ECO_TEXT] OUT_DIR
#   CORPUS_DIR  build/test-jvm/corpus/jvm (or a copy): <suite>/<T>.mlir (bytecode) and <T>.ecoc.mlir (ecoc text)
#   M1_JVM_MLIR the compiler under the JVM profile in SSA-form jvm dialect (eco-jvmc M1.mlir --emit=jvm-mlir -o X)
#   M1_ECO_TEXT optional: the same compiler's eco text (ecoc --emit=mlir M1.mlir 2> X), for _call_kind matching
# env ECO_JVMC (default build/runtime/src/codegen/jvm/eco-jvmc)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
C="$1"; M1="$2"; O="$3"; mkdir -p "$O"
J="${ECO_JVMC:-/work/build/runtime/src/codegen/jvm/eco-jvmc}"
: > "$O/pairs.txt"
for e in "$C"/*/*.ecoc.mlir; do
    b="${e%.ecoc.mlir}"; s="$(basename "$(dirname "$b")")"; t="$(basename "$b")"
    mkdir -p "$O/jvm/$s"
    "$J" "$b.mlir" --emit=jvm-mlir -o "$O/jvm/$s/$t.jvm.mlir" > /dev/null 2>&1 || continue
    echo "$O/jvm/$s/$t.jvm.mlir:$e" >> "$O/pairs.txt"
done
python3 -I "$HERE/census_static.py" --label corpus --tsv "$O/corpus-static.tsv" --patterns "$O/corpus-patterns.tsv" "@$O/pairs.txt"
python3 -I "$HERE/census_static.py" --label m1 --tsv "$O/m1-static.tsv" --patterns "$O/m1-patterns.tsv" "$M1"
