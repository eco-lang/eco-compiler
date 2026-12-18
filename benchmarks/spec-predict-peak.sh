#!/bin/bash
# spec-predict-peak.sh <id> <eco-run|aot> <variant> [<eco-run binary>]: one D1 row of the
# spec-predict loop: run.mjs over the jit-core set (26 workloads), the bound round's peak.sh /
# peak-pin.sh / peak-o0.sh with the same settings: --skip-elm --skip-js --warmup 1 --runs 5
# --processes 3, eco-run flags --no-cache -O2 (--no-cache -O0 for variant o0; -O2 explicit since
# eco-run's default became -O0, 2026-12-18).
#
#   variant o2   12 CPUs, -O2 (the verdict row; baseline 1.071)
#           p4   the whole run.mjs tree under taskset -c 0-3 (information; baseline 1.024)
#           o0   eco-run -O0 against AOT -O=0 (information; baseline 1.045)
#
# Writes $RAW_ROOT/<id>/peak-<variant>.{json,txt}, load-/top-<variant>.txt (aot rows: aot-<variant>.*)
# and appends a line to $RAW_ROOT/<id>/rows.log. Fails if run.mjs fails, a workload's self-check
# is not ok, or a size differs from the baseline's. Time limit 900 s per row (the baseline rows
# took 3.5-4.5 min).
set -u
. /work/benchmarks/spec-predict-common.sh
need_args 3 "spec-predict-peak.sh <id> <eco-run|aot> <o2|p4|o0> [<eco-run binary>]" "$@"
ID=$1; ENGINE=$2; V=$3; ERUN=${4:-}
check_id "$ID"
case "$V" in o2|p4|o0) ;; *) die "variant must be o2, p4 or o0";; esac
case "$ENGINE" in
  eco-run) check_erun "$ERUN"; FLAGS="--no-cache -O2"; [ "$V" = o0 ] && FLAGS="--no-cache -O0"; L=peak-$V ;;
  aot) FLAGS=""; L=aot-$V ;;
  *) die "engine must be eco-run or aot" ;;
esac
AOT=$KEEP/bench-aot; [ "$V" = o0 ] && AOT=$KEEP/bench-aot-o0
R=$RAW_ROOT/$ID; mkdir -p "$R"
WK=$RAW_ROOT/work/$ID-$L; rm -rf "$WK"; mkdir -p "$WK"
NAMES=$(grep -v '^#' $KEEP/jit-core.txt | awk 'NF {print $1}' | tr '\n' ' ')
# ONLY="<names>": a subset (smoke checks and tuning only; such a row is not a D1 result and the
# summary's D1 table must not be read from it).
[ -n "${ONLY:-}" ] && NAMES=$ONLY
cp -R $KEEP/benchmarks/elm.json $KEEP/benchmarks/run.mjs $KEEP/benchmarks/src "$WK/"
# Scratch copy only (as the bound round): keep each process's figures in results.json.
sed -i 's|^    ecoNativePeakMiB: mib(n.peakKiB),$|    ecoNativePeakMiB: mib(n.peakKiB), ecoNativeProcs: n.processes, ecoNativeMinMs: n.minMedianMs, ecoNativeMaxMs: n.maxMedianMs,|' "$WK/run.mjs"
grep -q ecoNativeProcs "$WK/run.mjs" || die "run.mjs patch failed"
PIN=""; [ "$V" = p4 ] && PIN="taskset -c 0-3"
ensure_eco_home
wait_gate "$L"
echo "== $ID $L start $(date '+%F %T') load $(cut -d' ' -f1-3 /proc/loadavg) engine $ENGINE flags [$FLAGS] variant $V warmup 1 runs 5 procs 3 $( [ -n "$ERUN" ] && row_facts "$ERUN" )" | tee -a "$R/rows.log"
( i=0; while :; do cut -d" " -f1 /proc/loadavg; i=$((i+1)); [ $((i % 3)) = 0 ] && top -b -n1 -w 200 | sed -n '8,12p' >> "$R/top-$V-$ENGINE.txt"; sleep 5; done ) > "$R/load-$L.txt" & MON=$!
t0=$SECONDS
( cd "$WK" && ulimit -c 0 && ECO_HOME=$ECO_HOME_DIR ECO=/work/benchmarks/spec-predict-wrap.sh WRAP_ENGINE=$ENGINE \
  WRAP_FLAGS="$FLAGS" WRAP_ERUN="$ERUN" WRAP_AOT="$AOT" WRAP_MLIR=$KEEP/bench-opt.mlir \
  timeout --kill-after=10 900 $PIN node run.mjs --skip-elm --skip-js --warmup 1 --runs 5 --processes 3 $NAMES ) \
  > "$R/$L.txt" 2>&1 &
RUN=$!
# Progress every 60 s (the workload run.mjs is on).
while kill -0 $RUN 2>/dev/null; do
  sleep 5
  [ $(( (SECONDS - t0) % 60 )) -lt 5 ] && echo "   $L $((SECONDS - t0)) s: $(grep '^running' "$R/$L.txt" | tail -1) load $(load1)"
done
wait $RUN; RC=$?
kill $MON 2>/dev/null
echo "   $L rc=$RC end $(date +%T) $((SECONDS - t0)) s load $(cut -d' ' -f1-3 /proc/loadavg) max-1min-load $(sort -g "$R/load-$L.txt" | tail -1)" | tee -a "$R/rows.log"
[ $RC = 124 ] && die "$L exceeded its 900 s limit (see $R/$L.txt)"
[ $RC = 0 ] || die "$L: run.mjs failed rc=$RC (see $R/$L.txt)"
[ -f "$WK/build/results.json" ] || die "$L: no results.json"
cp "$WK/build/results.json" "$R/$L.json"
python3 -I - "$R/$L.json" "$KEEP/baseline/peak-o2.json" "${ONLY:-}" <<'EOF' || die "$L: output check failed"
import json, sys
row = {w["name"]: w for w in json.load(open(sys.argv[1]))["workloads"]}
base = {w["name"]: w for w in json.load(open(sys.argv[2]))["workloads"]}
names = sys.argv[3].split() if len(sys.argv) > 3 and sys.argv[3] else list(base)
bad = [n for n in names if n not in row or not row[n]["ok"] or row[n]["size"] != base[n]["size"]]
if bad:
    print("workloads not ok or with another size than the baseline:", bad); sys.exit(1)
print(f"   output check: {len(row)} workloads ok, sizes as the baseline")
EOF
rm -rf "$WK"
