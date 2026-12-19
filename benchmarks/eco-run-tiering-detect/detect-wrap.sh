#!/bin/bash
# detect-wrap.sh: the ECO wrapper that examples/benchmarks/run.mjs calls as `$ECO make ...` in the
# W4 rows of the detector comparison (detect-run.py). It ignores the source: every row runs the
# same fixed optimized-mode Bench MLIR ($WRAP_MLIR). <out> becomes a launcher:
#   exec $WRAP_ERUN $WRAP_FLAGS <out>.mlir -- "$@"
set -euo pipefail
[ "$1" = make ] || { echo "detect-wrap: only make" >&2; exit 2; }
out=""; for a in "$@"; do case "$a" in --output=*) out="${a#--output=}";; esac; done
case "$out" in *.js|"") echo "detect-wrap: native output only" >&2; exit 2;; esac
cp "$WRAP_MLIR" "$out.mlir"
abs=$(cd "$(dirname "$out")" && pwd)/$(basename "$out").mlir
printf '#!/bin/sh\nexec %s %s "%s" -- "$@"\n' "${WRAP_ERUN:?}" "${WRAP_FLAGS:-}" "$abs" > "$out"
chmod +x "$out"
