#!/bin/bash
# spec-predict-probe.sh <id> <eco-run binary>: D2 of the spec-predict loop, speculation accounting
# on Bench workloads under eco-run with unit logs (fixed optimized Bench MLIR, -O2 --no-cache
# --report-lowering, ECO_RUN_UNIT_LOG; -O2 explicit since eco-run's default became -O0, 2026-12-18).
#
#   json-long   json=25000 --warmup 262 --runs 10: the bound round's specprobe.sh row "new-refs-long",
#               same command (baseline: 478 speculative units lowered, 3.79 CPU-s, 51 used).
#   <workload>  each of the D2 list below, `--json --warmup 1 --runs 5 <w>=<D1 size>`: one process of
#               D1's shape (baseline measured at loop setup, 2026-12-17).
#
# Writes $RAW_ROOT/<id>/probe/<row>.{out,err,ulog.*} and appends to $RAW_ROOT/<id>/rows.log: the
# report's speculation rows and the unit log's accounting (spec-predict-ulog.py). Fails on a
# non-zero exit, a missing result, a self-check that is not ok, or a time limit (json-long 120 s,
# others 60 s).
set -u
. /work/benchmarks/spec-predict-common.sh
need_args 2 "spec-predict-probe.sh <id> <eco-run binary>" "$@"
ID=$1; ERUN=$2
check_id "$ID"; check_erun "$ERUN"
R=$RAW_ROOT/$ID; O=$R/probe; mkdir -p "$O"
M=$KEEP/bench-opt.mlir
# The D2 list: the study's ten workloads (plans/eco-run-static-speculation-prediction.md section 2),
# which include the ones that reach the most code (expr-parser, json, word-freq, string-search-split-rope,
# bytes-dynamic). <name>=<size>: D1's native sizes; expr-parser (not in jit-core) its native size.
D2="json=25000 mandelbrot=2200 bytes-dynamic=840000 list-prepend-append=2000000 expr-parser=$(cat $KEEP/expr-parser.size) binary-trees=1100 dict=350000 word-freq=220000 string-search-split-rope=2900 hashed-spine=2600000"
ensure_eco_home

# row <label> <limit s> <bench args...>
row() {
  local L=$1 LIM=$2; shift 2
  wait_gate "probe $L"
  local l0; l0=$(load1)
  rm -f "$O/$L".ulog.*
  local t0 t1 rc
  t0=$(date +%s.%N)
  ( ulimit -c 0; ECO_HOME=$ECO_HOME_DIR ECO_RUN_UNIT_LOG=$O/$L.ulog timeout --kill-after=10 "$LIM" \
      "$ERUN" -O2 --no-cache --report-lowering "$M" -- --json "$@" > "$O/$L.out" 2> "$O/$L.err" )
  rc=$?
  t1=$(date +%s.%N)
  [ $rc = 124 ] && die "probe $L exceeded its $LIM s limit"
  [ $rc = 0 ] || die "probe $L: rc=$rc (see $O/$L.err)"
  local check
  check=$(python3 -I - "$O/$L.out" <<'EOF'
import json, sys
t = open(sys.argv[1]).read()
lines = t.split("\n")
s = lines.index("{"); e = lines.index("}", s)
w = json.loads("\n".join(lines[s:e + 1]))["workloads"][0]
print(f"{w['name']}/{w['size']}/{'ok' if w['ok'] else 'WRONG'} median {w['medianMs']}")
EOF
) || die "probe $L: no Bench result in $O/$L.out"
  case "$check" in */ok\ *) ;; *) die "probe $L: self-check failed: $check";; esac
  echo "$ID probe $L rc=$rc wall $(python3 -c "print(round($t1-$t0,3))") load $l0 -> $(load1) result $check args [$*] $(row_facts "$ERUN")" | tee -a "$R/rows.log"
  grep -E 'speculat|to guest main|exit report|units lowered after|lazy pauses  ' "$O/$L.err" | sed 's/^/  /' | tee -a "$R/rows.log"
  echo "  ulog $(python3 -I /work/benchmarks/spec-predict-ulog.py "$O/$L.ulog")" | tee -a "$R/rows.log"
}

echo "== $ID D2 start $(date '+%F %T')"
# NO_JSON_LONG=1: skip json-long (used once, at loop setup, to measure only the baseline figures
# the bound round did not take).
[ "${NO_JSON_LONG:-0}" = 1 ] || row json-long 120 --warmup 262 --runs 10 json=25000
for ws in $D2; do
  row "${ws%%=*}" 60 --warmup 1 --runs 5 "$ws"
done
echo "== $ID D2 done $(date '+%F %T')"
