#!/bin/bash
# spec-predict-eval.sh <id> <eco-run binary>: the evaluation stage of one spec-predict loop
# iteration (benchmarks/spec-predict-loop.md). Run only after the method is FROZEN (no change to
# its rule or constants after this). Strictly sequential, each row behind the start gate; stops at
# the first failing row; then prints the summary.
#
#   E1  spec-predict-selfbuild.sh: the compiler's self-build at -O2, 2 runs (about 5 min)
#   E2  the same at -O0, 1 run (about 2.5 min)
#   E3  spec-predict-startup.py: the compiler under eco-run doing `make --optimize` of the Bench
#       project (compiler/make-bench) and of the Hello project (compiler/make-hello), unit logs
#       (about 3 min: 89 s + 67 s, plus the gate)
#
# E1_RUNS=<n> changes the number of E1 runs (default 2, as the baseline).
set -u
. /work/benchmarks/spec-predict-common.sh
need_args 2 "spec-predict-eval.sh <id> <eco-run binary>" "$@"
ID=$1; ERUN=$2
check_id "$ID"; check_erun "$ERUN"
[ "$ID" != 00-baseline ] || die "00-baseline is the recorded baseline; measure a method id"
check_inputs
B=/work/benchmarks
mkdir -p "$RAW_ROOT/$ID"
echo "== $ID eval stage start $(date '+%F %T') erun $ERUN $(row_facts "$ERUN")" | tee -a "$RAW_ROOT/$ID/rows.log"
for i in $(seq 1 "${E1_RUNS:-2}"); do
  $B/spec-predict-selfbuild.sh "$ID" "o2-$i" "$ERUN" || die "E1 run $i failed"
done
$B/spec-predict-selfbuild.sh "$ID" o0-1 "$ERUN" -O0 || die "E2 failed"
python3 -I $B/spec-predict-startup.py "$ID" "$ERUN" compiler/make-bench:opt:lazy compiler/make-hello:opt:lazy \
  || die "E3 failed"
echo "== $ID eval stage done $(date '+%F %T')" | tee -a "$RAW_ROOT/$ID/rows.log"
python3 -I $B/spec-predict-summary.py "$ID" eval
