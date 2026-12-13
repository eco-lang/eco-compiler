#!/bin/bash
# Reproduces the lambda-set report runs: compiles each program with the saved
# Stage-1 JS compiler and the LSS / ABI-clone / staging reports on, stderr to
# out/<suite>__<test>.err. Usage: run.sh [suite/test ...]   (default: the list below)
set -u
REPO=/work
W=/tmp/jvm4/rc/lss
export GUIDA_JS_PATH=/tmp/jvm3/closeout/tools/guida.js
JOBS=${JOBS:-3}
PROGS=(
  elm/AnonymousFunctionTest
  elm/CovLambdaSetFunctionsDestructuredFromTuplesAndRecordsTest
  elm/LetNumberListOfClosuresTest
  elm/WideRecordDecoder300Test
  elm-core/ArrayCallbackKindsTest
  elm-json/JsonDecoderMixedValueFunctionCycleTest
  elm-parser/ParserCommentsTest
  stress-elm/ClosureCaptureVary
  stress-elm/DeepTreeMap
  stress-elm/EcoSystemSocket
  benchmarks/Bench
)
[ $# -gt 0 ] && PROGS=("$@")

mkdir -p "$W/out" "$W/proj"
if [ ! -d "$W/eco-home/0.2.0" ]; then mkdir -p "$W/eco-home"; cp -a "$HOME/.eco/0.2.0" "$W/eco-home/"; fi
cp -p "$REPO/test/jvm/eco-jvm-profile.json" "$W/config.json"

suite_flags() {
  case "$1" in
    eco-kernel|stress-elm) echo "--local-package eco/kernel=$REPO/eco-kernel-cpp --local-package eco/system=$REPO/system-kernel-cpp" ;;
    eco-system) echo "--local-package eco/system=$REPO/system-kernel-cpp --local-package eco/experimental=$REPO/experimental-kernel-cpp" ;;
    elm-http) echo "--local-package eco/system=$REPO/system-kernel-cpp" ;;
    benchmarks) echo "--local-package eco/system=$REPO/system-kernel-cpp --local-package eco/experimental=$REPO/experimental-kernel-cpp" ;;
    *) echo "" ;;
  esac
}
srcdir() { case "$1" in benchmarks) echo "$REPO/examples/benchmarks" ;; *) echo "$REPO/test/$1" ;; esac; }
for p in "${PROGS[@]}"; do
  s=${p%%/*}
  mkdir -p "$W/proj/$s"
  [ -e "$W/proj/$s/elm.json" ] || cp -p "$(srcdir $s)/elm.json" "$W/proj/$s/elm.json"
  [ -e "$W/proj/$s/src" ] || ln -sfn "$(srcdir $s)/src" "$W/proj/$s/src"
done

compile_one() {
  local p="$1" s=${1%%/*} t=${1#*/}
  local tag="${s}__${t}"
  local unset_args=()
  while IFS='=' read -r name _; do [ "$name" = ECO_HOME ] || unset_args+=(-u "$name"); done < <(env | grep -E '^ECO_[A-Z0-9_]*=' || true)
  local t0=$(date +%s)
  ( cd "$W/proj/$s" && env "${unset_args[@]}" ECO_HOME="$W/eco-home" \
      ECO_REPORT_LSS=1 ECO_REPORT_ABI_CLONE=1 ECO_REPORT_STAGING=1 \
      sh -c 'ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null; s=$(ulimit -s); k=500000; if [ "$s" != unlimited ] && [ $((s / 10 * 9)) -lt $k ]; then k=$((s / 10 * 9)); fi; exec node --stack-size=$k "$@"' sh \
      "$REPO/compiler/bin/index.js" make "src/$t.elm" --output="$W/out/$tag.mlir" --builddir="lss_$t" \
      --config="$W/config.json" $(suite_flags "$s") ) > "$W/out/$tag.err" 2>&1
  echo "$tag rc=$? secs=$(( $(date +%s) - t0 ))" >> "$W/out/status.txt"
}
export -f compile_one suite_flags
export W REPO
# first program of each suite alone (settles package caches), the rest JOBS at a time
declare -A seen; rest=()
for p in "${PROGS[@]}"; do s=${p%%/*}; if [ -z "${seen[$s]:-}" ]; then seen[$s]=1; compile_one "$p"; else rest+=("$p"); fi; done
[ ${#rest[@]} -gt 0 ] && printf '%s\n' "${rest[@]}" | xargs -P "$JOBS" -I{} bash -c 'compile_one "$0"' {}
# generic MLIR text for the papExtend call-kind counts, then the summary TSV
for f in "$W"/out/*.mlir; do /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect --mlir-print-op-generic "$f" > "${f%.mlir}.gen.txt" 2> "${f%.mlir}.gen.err"; done
python3 "$W/summarize.py" > /dev/null
