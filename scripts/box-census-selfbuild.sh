#!/bin/bash
# box-census-selfbuild.sh LABEL [ENV=VAL ...]
#
# The box census of the self-build (plans/primitive-boxing-elimination.md step 0): lowers the compiler's MLIR with
# ECO_INLINE_ALLOC=0 into a census binary (no longer required: since plans/primitive-boxing-zero.md §5 a primitive
# box always calls the runtime, so the census sees compiled boxes either way; kept so runs compare), runs that
# binary on the self-build workload (the compiler compiling itself, cold project cache, in a fresh project under
# the output directory so the bootstrap's own eco-stuff is untouched) with ECO_BOX_CENSUS_OUT set, and prints the
# scripts/box-census.py report. Output in build/box-census/LABEL/.
#
# ECO_CENSUS_MLIR picks the MLIR to lower: by default Stage 5's bin/eco-compiler.mlir (without lambda-set specialization). The
# workload's own output, LABEL/workload.mlir, is the compiler as the default engine (solver and LSS) compiles it,
# as Stage 7a does: pass it as ECO_CENSUS_MLIR to census the shipped compiler. The [ENV=VAL ...] arguments are set
# for the lowering.
set -euo pipefail
label=$1; shift
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BK=$ROOT/build/compiler/build-kernel
OUT=$ROOT/build/box-census/$label
MLIR=${ECO_CENSUS_MLIR:-$BK/bin/eco-compiler.mlir}
NATIVE=$ROOT/build/runtime/src/codegen/eco-boot-native
ENTRY=$ROOT/compiler/src/Terminal/Main.elm
ulimit -c 0
rm -rf "$OUT"
mkdir -p "$OUT/proj"
echo "[$label] lowering $MLIR with ECO_INLINE_ALLOC=0"
env "$@" ECO_INLINE_ALLOC=0 "$NATIVE" "$MLIR" -o "$OUT/census-bin" > "$OUT/lower.log" 2>&1
cp "$BK/elm.json" "$OUT/proj/elm.json"
ln -s "$ROOT/compiler/src" "$OUT/proj/src"
ln -s "$ROOT/build/compiler/version" "$OUT/proj/version"
echo "[$label] running the workload (the compiler compiles itself, cold project cache)"
( cd "$OUT/proj" && /usr/bin/time -v env ECO_BOX_CENSUS_OUT="$OUT/boxes.tsv" "$OUT/census-bin" make --optimize \
    --kernel-package eco/compiler --local-package eco/kernel="$ROOT/eco-kernel" \
    --local-package eco/system="$ROOT/system-kernel" \
    --output="$OUT/workload.mlir" "$ENTRY" > "$OUT/run.log" 2> "$OUT/run.time" )
{
    echo "MLIR: $MLIR"
    echo "cache: cold (fresh project $OUT/proj)"
    if [ -s "$OUT/boxes.tsv" ]; then
        python3 "$ROOT/scripts/box-census.py" --binary census-bin="$OUT/census-bin" "$OUT/boxes.tsv"
    else
        echo "total 0 int 0 float 0 char 0 (no census file: no box was counted)"
    fi
} | tee "$OUT/report.txt"
grep -E "Elapsed|Maximum resident" "$OUT/run.time" || true
