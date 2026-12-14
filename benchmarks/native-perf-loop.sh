#!/bin/bash
# native-perf-loop.sh: build and measure one step of the native performance loop
# (benchmarks/native-perf-loop.md; plan plans/native-perf-gaps-from-jvm-study.md).
#
#   native-perf-loop.sh build [--wipe-pkg]      cmake --build build; wipe the bench's own cache
#                                               (--wipe-pkg: also the package artifacts in ~/.eco)
#   native-perf-loop.sh bench <id>              build the bench binary with the tree (run.mjs build step)
#   native-perf-loop.sh suite <id> <label>      the suite at the history settings, recorded in
#                                               local-dev/bench-history/suite/ and stats-native-perf/
#   native-perf-loop.sh targets <id>            the target set: one process per workload, warm-up 5,
#                                               runs 25, GC exit statistics, /usr/bin/time figures
#   native-perf-loop.sh mlir <id>               the bench program's MLIR as text (after measuring)
#   native-perf-loop.sh step <id> <label>       build + bench + suite + targets + mlir (the normal step)
#   native-perf-loop.sh compare <ref> <id>      compare two steps (suite medians, target means)
#
# Every measured command refuses to start above a 1-minute load of 2.0 (set NPL_FORCE=1 to override).
# Logs: /work/stats-native-perf/<id>/ (git-ignored).
set -uo pipefail
ROOT=/work
OUT=$ROOT/stats-native-perf
BENCH=$ROOT/examples/benchmarks
BIN=$BENCH/build/bench
HIST=$ROOT/local-dev/bench-history
MACHINE=$(cat "$HIST/machine-name" 2>/dev/null || echo devbox-xeon6)
ulimit -c 0

# The target set (plan P0.3). name[=size]
TARGETS="cb-string-map-kernel cb-bytes-map-lambda ja-roundtrip string-slice-large=26000 levenshtein fasta
list-fold dc-array-map-boxed ctor-tokens string-search-affix-rope
string-search-affix-flat string-search-affix-utf8 string-slice-large string-slice-small
list-short list-map list-filter list-take-drop list-append list-reverse list-foldr list-map-cons
list-walk-map list-walk-take string-callbacks cb-list-accessor cb-list-any-kernel cb-list-filter-pap
cb-list-map2-kernel cb-array-filter-kernel cb-string-filter-char ki-char-case ki-starts-with
bytes-static bytes-dynamic bytes-f32-rows bytes-u8-rows bytes-frame bytes-frame-prefixed
ja-encode-text ja-decode-text string-append string-concat string-join"
TWARM=${NPL_WARMUP:-5}
TRUNS=${NPL_RUNS:-25}

die() { echo "native-perf-loop: $*" >&2; exit 1; }

idle() {
  [ "${NPL_FORCE:-0}" = 1 ] && return 0
  local load
  for _ in $(seq 1 60); do
    load=$(cut -d' ' -f1 /proc/loadavg)
    awk -v l="$load" 'BEGIN { exit !(l < 2.0) }' && return 0
    sleep 10
  done
  die "machine busy (load $load) for 10 minutes; NPL_FORCE=1 to override"
}

do_build() {
  local wipe=${1:-}
  cd $ROOT || exit 1
  echo "== cmake --build build"
  if ! cmake --build build > /tmp/npl-build.log 2>&1; then
    tail -40 /tmp/npl-build.log
    die "build failed (log /tmp/npl-build.log)"
  fi
  tail -2 /tmp/npl-build.log
  rm -rf "$BENCH/eco-stuff"
  if [ "$wipe" = "--wipe-pkg" ]; then
    find "$HOME/.eco" -name '*artifacts.dat' -delete
    echo "== package artifacts wiped"
  fi
}

do_bench() {
  local id=$1
  mkdir -p "$OUT/$id"
  cd "$BENCH" || exit 1
  rm -f "$BIN" "$BENCH/build/bench.mlir"
  echo "== building bench (optimized) for $id"
  local t0=$(date +%s)
  if ! ECO=$ROOT/local-dev/bench-eco-wrap.sh node run.mjs --skip-elm --skip-js --warmup 0 --runs 1 fib=1 \
      > "$OUT/$id/bench-build.log" 2>&1; then
    tail -30 "$OUT/$id/bench-build.log"
    die "bench build failed (log $OUT/$id/bench-build.log)"
  fi
  echo "   built in $(( $(date +%s) - t0 )) s"
  sha256sum "$BIN" | cut -c1-16 > "$OUT/$id/bench.sha"
  cp "$BENCH/build/bench.mlir" "$OUT/$id/bench.mlirbc"
  cd $ROOT
}

# The bench program's MLIR as text (--text-mlir), for reading and diffing codegen between steps.
# Run after the measurements, never during them.
do_mlir() {
  local id=$1
  mkdir -p "$OUT/$id"
  cd "$BENCH" || exit 1
  node $ROOT/compiler/bin/index.js make src/Bench.elm --optimize --text-mlir --output="$OUT/$id/bench.mlir" \
    --local-package=eco/system=$ROOT/system-kernel-cpp \
    --local-package=eco/experimental=$ROOT/experimental-kernel-cpp > "$OUT/$id/mlir-text.log" 2>&1 \
    || { tail -5 "$OUT/$id/mlir-text.log"; die "text MLIR failed"; }
  # Optimized-mode check (plan P0.4): template ops carry their callee.
  if grep -q '"eco.string.map"' "$OUT/$id/bench.mlir" && ! grep -q '"eco.string.map".*callee' "$OUT/$id/bench.mlir"; then
    echo "   WARNING: eco.string.map without callee: not an optimized build?"
  fi
  echo "   text MLIR: $OUT/$id/bench.mlir"
  cd $ROOT
}

do_suite() {
  local id=$1 label=$2
  mkdir -p "$OUT/$id"
  idle
  local load=$(cut -d' ' -f1 /proc/loadavg)
  cd "$BENCH" || exit 1
  echo "== suite for $id (load $load)"
  local t0=$(date +%s)
  if ! node run.mjs --skip-elm --skip-js --no-build --warmup 1 --runs 5 > "$OUT/$id/suite.txt" 2>&1; then
    tail -20 "$OUT/$id/suite.txt"
    echo "   suite run reported a failure (see $OUT/$id/suite.txt)"
  fi
  echo "   suite took $(( $(date +%s) - t0 )) s"
  grep -q "sizes: native" "$OUT/$id/suite.txt" || die "suite did not run at native sizes"
  cp "$BENCH/build/results.json" "$OUT/$id/suite.json"
  cd $ROOT
  local rid
  rid=$(date +%Y%m%d-%H%M%S)-npl-$id
  python3 $HIST/bin/suite-to-csv.py "$OUT/$id/suite.json" "$HIST/suite/$MACHINE" "$rid" \
    "native-perf-loop $id: $label" "$load" "" "local-dev/bench-eco-wrap.sh"
  echo "$rid" > "$OUT/$id/suite.runid"
}

do_targets() {
  local id=$1
  local d=$OUT/$id/targets
  mkdir -p "$d"
  idle
  echo "== target set for $id (warm-up $TWARM, runs $TRUNS)"
  local t0=$(date +%s)
  # A workload named without a size runs at its native size (the binary's own default is the JS size).
  "$BIN" --list --json > "$d/list.txt" 2>/dev/null
  python3 $ROOT/benchmarks/native-perf-loop.py sizes "$d/list.txt" > "$d/sizes.txt" || die "no workload list"
  for t in $TARGETS; do
    local f
    f=$(echo "$t" | tr '=' '@')
    case "$t" in
      *=*) ;;
      *) t="$t=$(awk -v n="$t" '$1 == n { print $2 }' "$d/sizes.txt")" ;;
    esac
    /usr/bin/time -f '%e %U %S %M' -o "$d/$f.time" "$BIN" --json --warmup "$TWARM" --runs "$TRUNS" "$t" \
      > "$d/$f.out" 2> "$d/$f.err"
    echo "   $t rc=$?"
  done | awk '{printf "%s%s", $0, (NR % 4 ? "" : "\n")} END {print ""}'
  echo "   targets took $(( $(date +%s) - t0 )) s"
  python3 $ROOT/benchmarks/native-perf-loop.py summarize "$d" > "$OUT/$id/targets.tsv"
  column -t -s$'\t' "$OUT/$id/targets.tsv"
}

cmd=${1:-}; shift || true
case "$cmd" in
  build) do_build "${1:-}" ;;
  bench) [ $# -ge 1 ] || die "bench <id>"; do_bench "$1" ;;
  mlir) [ $# -ge 1 ] || die "mlir <id>"; do_mlir "$1" ;;
  suite) [ $# -ge 2 ] || die "suite <id> <label>"; do_suite "$1" "$2" ;;
  targets) [ $# -ge 1 ] || die "targets <id>"; do_targets "$1" ;;
  step)
    [ $# -ge 2 ] || die "step <id> <label> [--wipe-pkg]"
    do_build "${3:-}"; do_bench "$1"; do_suite "$1" "$2"; do_targets "$1"; do_mlir "$1" ;;
  compare) [ $# -ge 2 ] || die "compare <ref> <id>"; python3 $ROOT/benchmarks/native-perf-loop.py compare "$OUT/$1" "$OUT/$2" ;;
  *) sed -n 2,16p "$0"; exit 2 ;;
esac
