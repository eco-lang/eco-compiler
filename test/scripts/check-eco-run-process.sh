#!/bin/sh
# The process behaviour of eco-run against the native executable built from the same MLIR
# (plans/eco-run-jit-10-parity-gate.md, Design 7): stdin, stdout and stderr kept apart, SIGINT,
# SIGTERM and a closed stdout pipe. Argv, exit codes and start-up failures are
# test/eco-run/run-eco-run-tests.sh's (plans/eco-run-jit-07-host-binary.md).
#
#   usage: check-eco-run-process.sh <repo-root> <build-dir> <eco-run> <node>
#
# The probes (test/eco-run-probes/src) are compiled once with Stage 1 and lowered with
# eco-boot-native; each scenario runs the executable, then eco-run on the same MLIR with the
# executable's path as argv[0] and the words of ECO_RUN_EXTRA_FLAGS (Design 2a). Optimized mode
# (-O2), or dev mode (-O0) with ECO_E2E_DEV_MODE. eco-run's crash report is off: it is a declared
# difference from the native executable (plans/eco-run-jit-15-tooling-and-release.md, Step 9).
set -eu
export ECO_RUN_CRASH_REPORT=0

ROOT=${1:?usage: check-eco-run-process.sh <repo-root> <build-dir> <eco-run> <node>}
BUILD=${2:?usage: check-eco-run-process.sh <repo-root> <build-dir> <eco-run> <node>}
ECORUN=${3:?usage: check-eco-run-process.sh <repo-root> <build-dir> <eco-run> <node>}
NODE=${4:?usage: check-eco-run-process.sh <repo-root> <build-dir> <eco-run> <node>}
NATIVE="$BUILD/runtime/src/codegen/eco-boot-native"
W="$BUILD/test/eco-run-process"
PROJ="$BUILD/test/eco-run-probes"
rm -rf "$W" "$PROJ"
mkdir -p "$W" "$PROJ"
cp "$ROOT/test/eco-run-probes/elm.json" "$PROJ/elm.json"
cp -R "$ROOT/test/eco-run-probes/src" "$PROJ/src"
ulimit -c 0
MODE="--optimize"; OPT="-O2"; NOPT=""
if [ -n "${ECO_E2E_DEV_MODE:-}" ] && [ "$ECO_E2E_DEV_MODE" != 0 ]; then MODE=""; OPT="-O0"; NOPT="-O=0"; fi
EXTRA=${ECO_RUN_EXTRA_FLAGS:-}

failed=0
# result <name> <ok: 0|1> <what was seen>
result() {
    if [ "$2" = 1 ]; then
        echo "PASS eco-run-process/$1"
    else
        echo "FAIL eco-run-process/$1: $3"
        failed=$((failed + 1))
    fi
}

# `python3 -c "$DFL" <program> <args...>` execs the program with SIGINT and SIGTERM at their default
# dispositions. A background job of a non-interactive sh starts with SIGINT ignored, and the native
# executable resets it only through its GC-statistics handler, which a Release build does not have.
# It is a command, not a shell function: a function started with `&` runs in a subshell, and `$!`
# would be that subshell, not the program.
DFL='import os,signal,sys; signal.signal(signal.SIGINT, signal.SIG_DFL); signal.signal(signal.SIGTERM, signal.SIG_DFL); os.execvp(sys.argv[1], sys.argv[1:])'

# build <Probe>: $W/<Probe>.mlir (Stage 1) and the executable $W/<Probe>; 1 on failure.
build() {
    # The stack rule of test/NodeBigStack.hpp, in this subshell only: the probes themselves run with
    # the caller's stack limit, as a user's program does.
    ( ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true
      s=$(ulimit -s); K=500000
      if [ "$s" != unlimited ] && [ $((s / 10 * 9)) -lt $K ]; then K=$((s / 10 * 9)); fi
      cd "$PROJ" && GUIDA_JS_PATH="$BUILD/compiler/build-xhr/bin/guida.js" \
        "$NODE" --stack-size=$K "$ROOT/compiler/bin/index.js" make "src/$1.elm" $MODE \
        --local-package eco/system="$ROOT/system-kernel" \
        --local-package eco/experimental="$ROOT/experimental-kernel" \
        --output="$W/$1.mlir" ) > "$W/$1.build.log" 2>&1 || return 1
    # shellcheck disable=SC2086  # NOPT is empty or one word
    "$NATIVE" "$W/$1.mlir" -o "$W/$1" $NOPT >> "$W/$1.build.log" 2>&1
}

# ecorun <Probe> <args...>: eco-run with the executable's argv[0].
ecorun() {
    m=$1; shift
    rm -f "$W/$m.ready"
    # shellcheck disable=SC2086  # EXTRA is blank-separated flags (Design 2a)
    "$ECORUN" "$OPT" --program-name="$W/$m" --ready-file="$W/$m.ready" $EXTRA "$W/$m.mlir" "$@"
}

# cutstats <file>: removes the GC statistics (Design 5 rule 1) in place: the stderr header line
# and the stdout block, each with the empty lines that end the file.
cutstats() {
    sed -e '/^\[gc-stats\] /,$d' -e '/^=== GC Statistics ===$/,$d' "$1" > "$1.cut"
    awk 'NF { while (n > 0) { print ""; n-- } print; next } { n++ }' "$1.cut" > "$1"
    rm -f "$1.cut"
}

# waitready <file>: polls for the line `ready` every 0.1 s, for up to 120 s (eco-run lowers
# first); 1 on a timeout.
waitready() {
    i=0
    while [ "$i" -lt 1200 ]; do
        grep -qx ready "$1" 2>/dev/null && return 0
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

for P in ProbeStreams ProbeSleep ProbeFlood; do
    if ! build "$P"; then
        tail -20 "$W/$P.build.log"
        echo "FAIL eco-run-process/build-$P: see $W/$P.build.log"
        exit 1
    fi
done

# stdin: the lines of a pipe reach the program.
n_out=$(printf 'l1\nl2\n' | "$W/ProbeStreams" 2>/dev/null || true)
j_out=$(printf 'l1\nl2\n' | ecorun ProbeStreams 2>/dev/null || true)
if printf '%s\n' "$n_out" | grep -qx 'stdin lines: 2' && printf '%s\n' "$j_out" | grep -qx 'stdin lines: 2'; then
    result stdin 1 ""
else
    result stdin 0 "native: $(printf '%s' "$n_out" | grep 'stdin' || echo none); eco-run: $(printf '%s' "$j_out" | grep 'stdin' || echo none)"
fi

# streams-apart: stdout and stderr are separate streams, each line on its own.
"$W/ProbeStreams" > "$W/n.o" 2> "$W/n.e" < /dev/null || true
ecorun ProbeStreams > "$W/j.o" 2> "$W/j.e" < /dev/null || true
for f in n.o n.e j.o j.e; do cutstats "$W/$f"; done
ok=1; seen=""
for r in n j; do
    grep -qx 'out: to-stdout' "$W/$r.o" || { ok=0; seen="$seen $r: stdout lacks out"; }
    grep -q 'err: to-stderr' "$W/$r.o" && { ok=0; seen="$seen $r: stdout has err"; }
    grep -qx 'err: to-stderr' "$W/$r.e" || { ok=0; seen="$seen $r: stderr lacks err"; }
    grep -q 'out: to-stdout' "$W/$r.e" && { ok=0; seen="$seen $r: stderr has out"; }
done
cmp -s "$W/n.o" "$W/j.o" || { ok=0; seen="$seen; stdout differs"; }
cmp -s "$W/n.e" "$W/j.e" || { ok=0; seen="$seen; stderr differs"; }
result streams-apart "$ok" "$seen"

# signal <name> <SIG> <status>: the program waiting in Process.sleep ends by the signal.
signal_case() {
    name=$1; sig=$2; want=$3
    rm -f "$W/s.no" "$W/s.ne" "$W/s.jo" "$W/s.je"
    python3 -c "$DFL" "$W/ProbeSleep" > "$W/s.no" 2> "$W/s.ne" < /dev/null &
    pid=$!
    if ! waitready "$W/s.no"; then
        kill -KILL "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
        result "$name" 0 "native: no 'ready' line in $W/s.no after 120 s"
        return
    fi
    kill "-$sig" "$pid"
    st_n=0; wait "$pid" || st_n=$?
    rm -f "$W/ProbeSleep.ready"
    # shellcheck disable=SC2086  # EXTRA is blank-separated flags (Design 2a)
    python3 -c "$DFL" "$ECORUN" "$OPT" --program-name="$W/ProbeSleep" --ready-file="$W/ProbeSleep.ready" $EXTRA \
        "$W/ProbeSleep.mlir" > "$W/s.jo" 2> "$W/s.je" < /dev/null &
    pid=$!
    if ! waitready "$W/s.jo"; then
        kill -KILL "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
        result "$name" 0 "eco-run: no 'ready' line in $W/s.jo after 120 s"
        return
    fi
    kill "-$sig" "$pid"
    st_j=0; wait "$pid" || st_j=$?
    cutstats "$W/s.ne"; cutstats "$W/s.je"
    if [ "$st_n" = "$want" ] && [ "$st_j" = "$want" ] && cmp -s "$W/s.ne" "$W/s.je"; then
        result "$name" 1 ""
    else
        result "$name" 0 "status native $st_n, eco-run $st_j (want $want); stderr $(cmp -s "$W/s.ne" "$W/s.je" && echo equal || echo differs: $W/s.ne $W/s.je)"
    fi
}
signal_case sigint INT 130
signal_case sigterm TERM 143

# closed-pipe: the reader goes away; a write fails with EPIPE (SIGPIPE is ignored), the program
# reports it and ends with its own status.
rm -f "$W/p.ne" "$W/p.nst" "$W/p.je" "$W/p.jst" "$W/ProbeFlood.ready"
{ st=0; python3 -c "$DFL" "$W/ProbeFlood" < /dev/null 2> "$W/p.ne" || st=$?; echo "$st" > "$W/p.nst"; } | head -n 1 > /dev/null
# shellcheck disable=SC2086  # EXTRA is blank-separated flags (Design 2a)
{ st=0; python3 -c "$DFL" "$ECORUN" "$OPT" --program-name="$W/ProbeFlood" --ready-file="$W/ProbeFlood.ready" $EXTRA \
    "$W/ProbeFlood.mlir" < /dev/null 2> "$W/p.je" || st=$?; echo "$st" > "$W/p.jst"; } | head -n 1 > /dev/null
st_n=$(cat "$W/p.nst"); st_j=$(cat "$W/p.jst")
if [ "$st_n" = 3 ] && [ "$st_j" = 3 ] && head -n 1 "$W/p.ne" | grep -q '^write failed: ' \
   && head -n 1 "$W/p.je" | grep -q '^write failed: '; then
    result closed-pipe 1 ""
else
    result closed-pipe 0 "status native $st_n, eco-run $st_j (want 3); stderr native '$(head -n 1 "$W/p.ne")', eco-run '$(head -n 1 "$W/p.je")'"
fi

if [ "$failed" -ne 0 ]; then
    echo "eco-run-process: $failed failed"
    exit 1
fi
echo "eco-run-process: all passed"
