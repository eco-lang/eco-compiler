#!/usr/bin/env bash
# RA-shapes micro-benchmark baseline (re-runnable after the shapes change).
# Usage: run-bench.sh [WORKDIR]   (default /tmp/jvm3/ra/bench)
# Copies the benchmark sources and test/elm/elm.json into WORKDIR, uses a private ECO_HOME
# seeded from ~/.eco/0.2.0, compiles each program to a jar (JVM profile, via eco make
# --output=x.jar with the JS-hosted compiler) and to default-config MLIR, then runs each once:
#   JVM: java -Xss16m -Xlog:gc*:file=... -jar x.jar       (timed with /usr/bin/time -v)
#   JVM: the same under JfrWrap for allocation by class   (separate run, not timed)
#   native reference: ecoc --emit=jit x.mlir              (timed)
# Results: WORKDIR/results/<Bench>.{jvm.time,jvm.out,gc.log,alloc.txt,jit.time,jit.out}
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="${REPO:-/work}"
BUILD="${BUILD:-$REPO/build}"
W="${1:-/tmp/jvm3/ra/bench}"
JAVA="${JAVA:-$BUILD/toolchain/jdk/bin/java}"
JAVAC="${JAVAC:-$BUILD/toolchain/jdk/bin/javac}"
JFR="${JFR:-$BUILD/toolchain/jdk/bin/jfr}"
ECOC="${ECOC:-$BUILD/runtime/src/codegen/ecoc}"
export ECO_JVMC="${ECO_JVMC:-$BUILD/runtime/src/codegen/jvm/eco-jvmc}"
export ECO_JVM_RUNTIME_JAR="${ECO_JVM_RUNTIME_JAR:-$BUILD/jvm/eco-runtime.jar}"
export GUIDA_JS_PATH="${GUIDA_JS_PATH:-$BUILD/compiler/build-xhr/bin/guida.js}"
BENCHES="${BENCHES:-BenchRecordFold BenchListInt BenchDictInt}"
mkdir -p "$W/src" "$W/results" "$W/tools"
cp -p "$HERE"/bench/*.elm "$W/src/"
cp -p "$REPO/test/elm/elm.json" "$W/elm.json"
if [ ! -d "$W/eco-home/0.2.0" ]; then
    mkdir -p "$W/eco-home"
    cp -a "$HOME/.eco/0.2.0" "$W/eco-home/0.2.0"
fi
touch "$W/eco-home/0.2.0/packages/registry.dat"
export ECO_HOME="$W/eco-home"
"$JAVAC" -cp "$ECO_JVM_RUNTIME_JAR" -d "$W/tools" "$HERE/JfrWrap.java"
cd "$W"
for b in $BENCHES; do
    node --stack-size=65500 "$REPO/compiler/bin/index.js" make "src/$b.elm" --output="$W/$b.jar" > "results/$b.make-jar.log" 2>&1
    node --stack-size=65500 "$REPO/compiler/bin/index.js" make "src/$b.elm" --output="$W/$b.mlir" > "results/$b.make-mlir.log" 2>&1
done
for b in $BENCHES; do
    /usr/bin/time -v -o "results/$b.jvm.time" "$JAVA" -Xss16m -Xlog:gc*:file="results/$b.gc.log" \
        -jar "$W/$b.jar" > "results/$b.jvm.out" 2>&1 || echo "$b: jvm run failed" >&2
    "$JAVA" -Xss16m -Djfrwrap.out="results/$b.jfr" -cp "$W/tools:$W/$b.jar" JfrWrap \
        > /dev/null 2>&1 || echo "$b: jfr run failed" >&2
    if [ -s "results/$b.jfr" ]; then
        "$JFR" print --json --stack-depth 6 --events jdk.ObjectAllocationSample "results/$b.jfr" > "results/$b.alloc.json"
        python3 -I "$HERE/jfr_alloc.py" "results/$b.alloc.json" > "results/$b.alloc.txt"
        rm -f "results/$b.alloc.json"
    fi
    /usr/bin/time -v -o "results/$b.jit.time" "$ECOC" --emit=jit "$W/$b.mlir" \
        > "results/$b.jit.out" 2>&1 || echo "$b: jit run failed" >&2
done
printf 'bench\tjvm_wall\tjvm_user\tjvm_maxrss_kb\tjit_wall\tjit_user\tjit_maxrss_kb\n'
for b in $BENCHES; do
    g() { grep -E "$1" "$2" | sed 's/.*: //'; }
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$b" \
        "$(g 'Elapsed' results/$b.jvm.time)" "$(g 'User time' results/$b.jvm.time)" "$(g 'Maximum resident' results/$b.jvm.time)" \
        "$(g 'Elapsed' results/$b.jit.time)" "$(g 'User time' results/$b.jit.time)" "$(g 'Maximum resident' results/$b.jit.time)"
done
