#!/usr/bin/env bash
# RB-boxing dynamic census over E2E programs: lowers each corpus program (bytecode MLIR, JVM profile)
# to a jar with eco-jvmc and runs it once under the box-census agent, stdin from /dev/null, 60 s limit.
# Usage: run-dyn-corpus.sh CORPUS_DIR OUT_DIR SUITE...
#   CORPUS_DIR  e.g. build/test-jvm/corpus/jvm (or a private copy): <suite>/<Test>.mlir
#   env: ECO_JVMC, RUNTIME_JAR, AGENT_JAR, JAVA, JOBS (default 6)
set -uo pipefail
C="$1"; O="$2"; shift 2
ECO_JVMC="${ECO_JVMC:-/tmp/jvm3/closeout/tools/eco-jvmc}"
RUNTIME_JAR="${RUNTIME_JAR:-/tmp/jvm3/closeout/tools/eco-runtime.jar}"
AGENT_JAR="${AGENT_JAR:-/tmp/jvm4/rb/agent/box-census-agent.jar}"
JAVA="${JAVA:-/tmp/jvm4/rb/jdk/jdk-27.0.1.1+4/bin/java}"
export FLAGS_FILE="${FLAGS_FILE:-}"
export C O ECO_JVMC RUNTIME_JAR AGENT_JAR JAVA
mkdir -p "$O"
one() {
    s="$1"; t="$2"
    d="$O/$s"; mkdir -p "$d"
    "$ECO_JVMC" "$C/$s/$t.mlir" -o "$d/$t.jar" > "$d/$t.jvmc.log" 2>&1 || { echo "$s/$t lower-fail" > "$d/$t.status"; return; }
    ( cd "$d" && timeout 60 "$JAVA" -Xss16m -javaagent:"$AGENT_JAR=$d/$t" ${FLAGS_FILE:+-Deco.flags.file=$FLAGS_FILE} -cp "$RUNTIME_JAR:$d/$t.jar" eco.program.Main \
        < /dev/null > "$d/$t.out" 2>&1 )
    echo "$s/$t exit=$?" > "$d/$t.status"
    rm -f "$d/$t.jar"
}
export -f one
for s in "$@"; do
    for f in "$C/$s"/*.mlir; do
        b="$(basename "$f" .mlir)"
        case "$b" in *.ecoc|*.gen|*.jvm) continue ;; esac
        echo "$s $b"
    done
done | xargs -P "${JOBS:-6}" -n 2 bash -c 'one "$0" "$1"'
