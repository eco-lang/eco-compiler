#!/usr/bin/env bash
# run-rows.sh <tools-dir> <out-dir> [rows...]
#
# Phase-6 benchmark protocol (plan jvm-phase6-05, K8): build examples/benchmarks/src/Bench.elm to a jar
# with the JVM tools in <tools-dir>, then run each row natively and on the JVM in N separate processes
# (native: warm-up 3 / runs 11; JVM steady: warm-up 20 / runs 15, as the phase-5 final-tree run), and
# report the minimum and median of the process medians.
#
# <tools-dir> layout (see /tmp/jvm6/W0/baseline-tools for the phase-5 final one):
#   bin/guida.js bin/eco-jvmc bin/eco-runtime.jar   the JS-hosted eco front end and the JVM back end
#   share/eco/system/system-kernel-cpp,             eco/system and eco/experimental sources, found by
#   share/eco/experimental/experimental-kernel-cpp  guida.js as <bin>/../share (copies or symlinks)
#   eco-home/       (optional) ECO_HOME package cache; default: the baseline's
#   native-prog/bench (optional) native program;    default: the baseline's (md5 c4300dc6...)
#   Missing bin/guida.js or share/ fall back to the baseline's, with a note in the log.
#   To test a new eco-jvmc / runtime jar only: mkdir T/bin; cp them there; ln -s the baseline guida.js.
#
# Rows: default every row phase 6 claims. Env: PROCESSES (3), STEADY (20:15), WARMUP (3), RUNS (11),
# TIMEOUT (600), LOAD_MAX (2: wait for the 1-min load average below it, at most LOAD_WAIT_S=1200 s),
# SRC (examples/benchmarks/src to compile; default /work/examples/benchmarks/src),
# RUNMJS (default /work/examples/benchmarks/run.mjs), JAR (skip the build and use this bench.jar).
# The build runs without the heavy lock; the timed run holds flock /tmp/jvm2/heavy.lock.
# Output in <out-dir>: results.json, run.log, load.log, build-jvm.log, md5s.txt, suite/ (the shadow project).
set -u
BASE=/tmp/jvm6/W0/baseline-tools
J=/work/build/toolchain/jdk/bin
[ $# -ge 2 ] || { sed -n '2,25p' "$0"; exit 2; }
T=$(readlink -f "$1"); OUT=$(readlink -m "$2"); shift 2
DEFAULT_ROWS="bytes-frame bytes-frame-prefixed
string-search-contains-flat string-search-contains-utf8 string-search-contains-rope
string-search-indexes-flat string-search-indexes-utf8 string-search-indexes-rope
string-search-split-flat string-search-split-utf8 string-search-split-rope
string-search-affix-flat string-search-affix-utf8 string-search-affix-rope string-search-rope-tiny-leaves
string-html-scan list-take-drop list-append list-length list-reverse list-foldr list-indexed-map
list-map-cons list-filter-map list-map list-walk-map list-walk-take cb-list-accessor
cb-list-map2-kernel cb-list-any-kernel dc-list-mapn hot-lambda list-short nqueens sudoku sort base64
utf8-bytes adler32 bytes-dynamic bytes-static"
if [ "${1:-}" = ALL ]; then ROWS=""; elif [ $# -gt 0 ]; then ROWS="$*"; else ROWS=$(echo $DEFAULT_ROWS); fi
STEADY_FLAG=--steady-only; [ "${STEADY_ONLY:-1}" = 0 ] && STEADY_FLAG=
PROCESSES=${PROCESSES:-3} STEADY=${STEADY:-20:15} WARMUP=${WARMUP:-3} RUNS=${RUNS:-11} TIMEOUT=${TIMEOUT:-600}
LOAD_MAX=${LOAD_MAX:-2} LOAD_WAIT_S=${LOAD_WAIT_S:-1200}
SRC=${SRC:-/work/examples/benchmarks/src} RUNMJS=${RUNMJS:-/work/examples/benchmarks/run.mjs}

mkdir -p "$OUT/suite/build" "$OUT/wrap/bin"
LOG=$OUT/run.log; : > "$LOG"
note() { echo "$*" | tee -a "$LOG"; }

# Tools: a private bin dir (wrap/bin) so guida.js sees wrap/share, whatever the tools dir lacks.
for f in eco-jvmc eco-runtime.jar; do
  [ -f "$T/bin/$f" ] || { note "missing $T/bin/$f"; exit 2; }
  ln -sfn "$T/bin/$f" "$OUT/wrap/bin/$f"
done
G=$T/bin/guida.js; [ -f "$G" ] || { G=$BASE/bin/guida.js; note "note: no $T/bin/guida.js, using $G"; }
cp -f "$G" "$OUT/wrap/bin/guida.js"   # a copy: guida.js resolves share/ next to its own directory
S=$T/share; [ -d "$S/eco/system" ] || { S=$BASE/share; note "note: no $T/share/eco/system, using $S"; }
ln -sfn "$S" "$OUT/wrap/share"
H=$T/eco-home; [ -d "$H" ] || H=$BASE/eco-home
NB=$T/native-prog/bench; [ -x "$NB" ] || NB=$BASE/native-prog/bench
rm -rf "$OUT/eco-home"; cp -a "$H" "$OUT/eco-home"
cp -f "$NB" "$OUT/suite/build/bench"
cp -f /work/examples/benchmarks/elm.json "$OUT/suite/elm.json"
cp -f "$RUNMJS" "$OUT/suite/run.mjs"
ln -sfn "$SRC" "$OUT/suite/src"
cat > "$OUT/wrap/eco-js.sh" <<EOF
#!/usr/bin/env bash
W=$OUT/wrap/bin
for v in \$(env | grep -oE '^ECO_[A-Z0-9_]*'); do [ "\$v" = ECO_HOME ] || unset "\$v"; done
export GUIDA_JS_PATH=\$W/guida.js ECO_JVMC=\$W/eco-jvmc ECO_JVM_RUNTIME_JAR=\$W/eco-runtime.jar
ulimit -s unlimited 2>/dev/null || ulimit -s "\$(ulimit -H -s)" 2>/dev/null
s=\$(ulimit -s); k=500000; if [ "\$s" != unlimited ] && [ \$((s / 10 * 9)) -lt \$k ]; then k=\$((s / 10 * 9)); fi
exec node --stack-size=\$k /work/compiler/bin/index.js "\$@"
EOF
chmod +x "$OUT/wrap/eco-js.sh"

cd "$OUT/suite" || exit 2
if [ -n "${JAR:-}" ]; then
  cp -f "$JAR" build/bench.jar; note "bench.jar copied from $JAR"
else
  rm -rf eco-stuff build/bench.jar
  ( time env ECO_HOME="$OUT/eco-home" "$OUT/wrap/eco-js.sh" make src/Bench.elm --output=build/bench.jar ) > "$OUT/build-jvm.log" 2>&1
  rc=$?; note "build bench.jar rc=$rc"; [ $rc = 0 ] || { tail -20 "$OUT/build-jvm.log"; exit 1; }
fi
md5sum "$T"/bin/eco-jvmc "$T"/bin/eco-runtime.jar "$OUT"/wrap/bin/guida.js "$NB" build/bench build/bench.jar > "$OUT/md5s.txt"
cat "$OUT/md5s.txt" >> "$LOG"

CMD=(node run.mjs --no-build --skip-elm --skip-js --warmup "$WARMUP" --runs "$RUNS" --jvm-steady "$STEADY"
     $STEADY_FLAG --processes "$PROCESSES" --timeout "$TIMEOUT" $ROWS)
exec 9>/tmp/jvm2/heavy.lock; flock 9
waited=0
while [ "$(awk -v m="$LOAD_MAX" '{print ($1<m)}' /proc/loadavg)" != 1 ] && [ $waited -lt "$LOAD_WAIT_S" ]; do sleep 10; waited=$((waited+10)); done
note "start $(date -u +%FT%TZ) load $(cut -d' ' -f1-3 /proc/loadavg) (waited ${waited}s)"
note "cd $OUT/suite && JAVA=$J/java ${CMD[*]}"
( while sleep 10; do echo "$(date -u +%T) $(cut -d' ' -f1-3 /proc/loadavg)"; done ) > "$OUT/load.log" 2>/dev/null &
SAMPLER=$!
JAVA=$J/java "${CMD[@]}" >> "$LOG" 2>&1 &
RUNPID=$!
# foreign load (P6-05): busy CPU outside the run's process tree, in cores, every 10 s (as /tmp/jvm6/P6-SC/run2.sh)
total_j() { awk '/^cpu /{print $2+$3+$4+$6+$7+$8}' /proc/stat; }
tree_j() { local pids="$1" new="$1" p; while [ -n "$new" ]; do new=$(for p in $new; do pgrep -P $p; done); pids="$pids $new"; done
  for p in $pids; do cat /proc/$p/stat 2>/dev/null; done | sed 's/.*) //' | awk '{s+=$12+$13+$14+$15} END{print s+0}'; }
: > "$OUT/foreign.log"; pt=$(total_j); pj=$(tree_j $RUNPID)
while kill -0 $RUNPID 2>/dev/null; do
  sleep 10; kill -0 $RUNPID 2>/dev/null || break
  t=$(total_j); j=$(tree_j $RUNPID); [ "$j" -lt "$pj" ] 2>/dev/null && j=$pj
  echo "$(date -u +%T) load=$(cut -d' ' -f1 /proc/loadavg) foreign_cores=$(awk -v t=$t -v pt=$pt -v j=$j -v pj=$pj 'BEGIN{printf "%.2f", ((t-pt)-(j-pj))/100/10}')" >> "$OUT/foreign.log"
  pt=$t; pj=$j
done
wait $RUNPID; rc=$?
kill $SAMPLER 2>/dev/null; wait $SAMPLER 2>/dev/null
note "foreign load max $(sed 's/.*foreign_cores=//' "$OUT/foreign.log" | sort -g | tail -1) cores (foreign.log)"
note "1-min load during the run (load.log, every 10 s): max $(awk '{if($2>m)m=$2}END{print m+0}' "$OUT/load.log"); rows' loadAtStart/loadAtEnd are in results.json"
note "end $(date -u +%FT%TZ) load $(cut -d' ' -f1-3 /proc/loadavg) rc=$rc"
exec 9>&-
cp -f build/results.json "$OUT/results.json"
exit $rc
