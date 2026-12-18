#!/bin/bash
# spec-predict-dev.sh <id> <eco-run binary>: the development stage of one spec-predict loop
# iteration (benchmarks/spec-predict-loop.md): D1, D2, D3, strictly one after another, each row
# behind the start gate (1-minute load < 1.5). Stops at the first failing row. Then prints the
# summary (spec-predict-summary.py <id>).
#
#   D1  spec-predict-peak.sh <id> eco-run o2   jit-core x 3 processes vs AOT (about 3.5 min)
#   D2  spec-predict-probe.sh <id>             json-long + the ten D2 workloads, unit logs (about 1.5 min)
#   D3  spec-predict-startup.py <id>           hello/run, bench/list, bench/ep1, dev and opt (about 1 min)
#
# Environment (all off by default; information rows with an existing baseline figure):
#   DEV_EXTRA=1   also D1 pinned to 4 CPUs (p4, baseline 1.024) and at -O0 (o0, baseline 1.045)
#                 (about 4 min each)
#   AOT_RETIME=1  also re-time the fixed AOT binary (aot-o2; drift check against the baseline's
#                 AOT row; about 1 min)
set -u
. /work/benchmarks/spec-predict-common.sh
need_args 2 "spec-predict-dev.sh <id> <eco-run binary>" "$@"
ID=$1; ERUN=$2
check_id "$ID"; check_erun "$ERUN"
[ "$ID" != 00-baseline ] || die "00-baseline is the recorded baseline; measure a method id"
check_inputs
B=/work/benchmarks
mkdir -p "$RAW_ROOT/$ID"
echo "== $ID dev stage start $(date '+%F %T') erun $ERUN $(row_facts "$ERUN")" | tee -a "$RAW_ROOT/$ID/rows.log"
$B/spec-predict-peak.sh "$ID" eco-run o2 "$ERUN" || die "D1 failed"
$B/spec-predict-probe.sh "$ID" "$ERUN" || die "D2 failed"
python3 -I $B/spec-predict-startup.py "$ID" "$ERUN" hello/run:dev:lazy hello/run:opt:lazy bench/list:dev:lazy \
  bench/list:opt:lazy bench/ep1:dev:lazy bench/ep1:opt:lazy || die "D3 failed"
if [ "${AOT_RETIME:-0}" = 1 ]; then $B/spec-predict-peak.sh "$ID" aot o2 || die "AOT re-time failed"; fi
if [ "${DEV_EXTRA:-0}" = 1 ]; then
  $B/spec-predict-peak.sh "$ID" eco-run p4 "$ERUN" || die "D1 p4 failed"
  $B/spec-predict-peak.sh "$ID" eco-run o0 "$ERUN" || die "D1 o0 failed"
fi
echo "== $ID dev stage done $(date '+%F %T')" | tee -a "$RAW_ROOT/$ID/rows.log"
python3 -I $B/spec-predict-summary.py "$ID" dev
