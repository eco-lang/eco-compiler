#!/usr/bin/env bash
# Reproduces RC-tsv/: callsites.py over the JVM-profile self-compile M1 (eco text) and the JVM E2E corpus
# (ecoc --emit=mlir text, build/test-jvm/corpus/jvm/<suite>/<T>.ecoc.mlir), and the higher-order kernel list.
set -euo pipefail
D="$(cd "$(dirname "$0")" && pwd)"; OUT="${OUT:-/tmp/jvm4/rc/out}"; mkdir -p "$OUT"
M1="${M1:-/tmp/jvm3/p01/m1post.txt}"; CORPUS="${CORPUS:-/work/build/test-jvm/corpus/jvm}"
python3 "$D/callsites.py" "$OUT" m1 "$M1" > "$OUT/m1-summary.txt"
python3 "$D/callsites.py" "$OUT" corpus $(find "$CORPUS" -name '*.ecoc.mlir' | sort) > "$OUT/corpus-summary.txt"
python3 "$D/ho_kernels.py" ~/.eco/0.2.0/packages/elm /work/eco-kernel-cpp /work/system-kernel-cpp > "$OUT/ho-kernels.tsv"
# LSS set sizes: lss-run.sh (saved guida.js, ECO_REPORT_LSS/ABI_CLONE/STAGING) then lss-summarize.py
