#!/bin/bash
# spec-predict-selfbuild.sh <id> <label> <eco-run binary> [eco-run flags]: one E1/E2 row of the
# spec-predict loop, the compiler's optimized self-build under eco-run. The bound round's
# selfbuild.sh, same command, cwd and environment: eco-run -O2 --report-lowering --no-cache [flags]
# --program-name=eco <compiler MLIR> -- make --optimize --kernel-package eco/compiler
# --local-package eco/kernel=/work/eco-kernel --local-package eco/system=/work/system-kernel
# --builddir=fin-self --output=<out> /work/compiler/src/Terminal/Main.elm, run in
# build/compiler/build-kernel under `env -i` with ECO_HOME=/tmp/eco-home-work; wall from this
# script's clock, peak RSS from /usr/bin/time; the build dir is deleted before and after.
# Only difference: the compiler MLIR is the loop's fixed copy ($KEEP/compiler.mlir, the same bytes
# as the round's eco-compiler-boot.mlir). -O2 is explicit since eco-run's default became -O0
# (2026-12-18); a level in [flags] comes later and wins (E2's -O0).
#
# Appends the row to $RAW_ROOT/<id>/self.log; raw files $RAW_ROOT/<id>/self/<label>.{out,err,rss}.
# Fails on a non-zero exit, a missing output, an output MLIR whose sha256 is not the fixed
# compiler.mlir's (the fixed point), or the time limit (600 s; the baseline took 143-148 s).
set -u
. /work/benchmarks/spec-predict-common.sh
need_args 3 "spec-predict-selfbuild.sh <id> <label> <eco-run binary> [eco-run flags]" "$@"
ID=$1; L=$2; ERUN=$3; shift 3
check_id "$ID"; check_erun "$ERUN"
R=$RAW_ROOT/$ID; O=$R/self; mkdir -p "$O" "$RAW_ROOT/work/$ID-self"
OUT=$RAW_ROOT/work/$ID-self/self.mlir
EXPECT=$(sha256sum "$KEEP/compiler.mlir" | cut -d' ' -f1)
clean() { for v in $BK/eco-stuff/*/; do rm -rf "${v}fin-self"; done; }
ensure_eco_home
wait_gate "self $L"
l0=$(load1)
clean
rm -f "$OUT"
echo "== $ID self $L start $(date '+%F %T') load $l0 flags [$*] limit 600 s"
t0=$(date +%s.%N)
( ulimit -c 0; cd $BK && env -i HOME=$HOME PATH=/usr/bin:/bin LANG=C.UTF-8 ECO_HOME=$ECO_HOME_DIR \
  timeout --kill-after=10 600 /usr/bin/time -f %M -o "$O/$L.rss" "$ERUN" -O2 --report-lowering --no-cache "$@" \
  --program-name=eco "$KEEP/compiler.mlir" -- \
  make --optimize --kernel-package eco/compiler --local-package eco/kernel=$W/eco-kernel \
  --local-package eco/system=$W/system-kernel --builddir=fin-self --output="$OUT" \
  $W/compiler/src/Terminal/Main.elm > "$O/$L.out" 2> "$O/$L.err"; echo $? > "$O/$L.rc"; date +%s.%N > "$O/$L.t1" ) &
RUN=$!
# The end time is taken in the subshell when the job exits (not by this polling loop).
while kill -0 $RUN 2>/dev/null; do
  sleep 5
  e=$(python3 -c "import time; print(int(time.time() - $t0))")
  [ $((e % 60)) -lt 5 ] && echo "   self $L ${e} s, load $(load1)"
done
wait $RUN
rc=$(cat "$O/$L.rc"); t1=$(cat "$O/$L.t1")
clean
sha=$(sha256sum "$OUT" 2>/dev/null | cut -d' ' -f1)
echo "$ID $L rc=$rc wall $(python3 -c "print(round($t1-$t0,2))") rss_kb $(tail -1 "$O/$L.rss" 2>/dev/null) load $l0 -> $(load1) mlir ${sha:0:16} flags [$*] $(row_facts "$ERUN") $(date '+%F %T')" | tee -a "$R/self.log"
grep -E 'speculat|to guest main|lazy pauses  ' "$O/$L.err" | sed 's/^/     /' | tee -a "$R/self.log"
[ $rc = 124 ] && die "self $L exceeded its 600 s limit"
[ $rc = 0 ] || die "self $L: rc=$rc (see $O/$L.err)"
[ -n "$sha" ] || die "self $L: no output MLIR"
[ "$sha" = "$EXPECT" ] || die "self $L: OUTPUT DIFFERS: $sha, expected $EXPECT (the fixed compiler.mlir)"
rm -f "$OUT"
echo "   output check: self.mlir == compiler.mlir"
