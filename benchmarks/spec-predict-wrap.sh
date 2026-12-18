#!/bin/bash
# spec-predict-wrap.sh: the ECO wrapper that examples/benchmarks/run.mjs calls as `$ECO make ...`
# in the D1 rows of the spec-predict loop (the bound round's wrap.sh / wrap-o0.sh). It ignores the
# source: every engine runs the SAME fixed optimized-mode Bench MLIR ($WRAP_MLIR).
#   WRAP_ENGINE=eco-run  <out> is a launcher: exec $WRAP_ERUN $WRAP_FLAGS <out>.mlir -- "$@"
#   WRAP_ENGINE=aot      <out> is a copy of the fixed AOT binary $WRAP_AOT (the bound round lowered
#                        it at row time with eco-boot-native; here it is lowered once at loop setup
#                        from the same MLIR with the same command and kept, spec-predict-loop.md 2)
set -euo pipefail
[ "$1" = make ] || { echo "spec-predict-wrap: only make" >&2; exit 2; }
out=""; for a in "$@"; do case "$a" in --output=*) out="${a#--output=}";; esac; done
case "$out" in *.js|"") echo "spec-predict-wrap: native output only" >&2; exit 2;; esac
cp "$WRAP_MLIR" "$out.mlir"
case "$WRAP_ENGINE" in
  aot) cp "${WRAP_AOT:?}" "$out" ;;
  eco-run) abs=$(cd "$(dirname "$out")" && pwd)/$(basename "$out").mlir
    printf '#!/bin/sh\nexec %s %s "%s" -- "$@"\n' "${WRAP_ERUN:?}" "${WRAP_FLAGS:-}" "$abs" > "$out"
    chmod +x "$out" ;;
  *) echo "spec-predict-wrap: engine?" >&2; exit 2 ;;
esac
