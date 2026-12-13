#!/usr/bin/env bash
# The RA closure patterns (RA-jvm-closures.md P1-P9) as Elm programs, on real generated code
# (plans/jvm-phase4-03-closure-lowering.md). Each program in src/ is compiled at ITER = N and 2N
# (the `ITER` token) to a jar with the JS-hosted compiler and $ECO_JVMC, run REPS times under
# AllocWrap (time and bytes since main, all threads), and reported as the median of
# (t(2N) - t(N)) / calls(N) and (bytes(2N) - bytes(N)) / calls(N), so start-up and warm-up of the
# first N are excluded. The checksum printed by each program must agree between eco-jvmc builds.
#
# Usage: run-elm-bench.sh [WORKDIR]   (default /tmp/jvm4/p03/ra-elm)
# Environment: ECO_JVMC (default <build>/runtime/src/codegen/jvm/eco-jvmc), ECO_JVM_RUNTIME_JAR,
#   GUIDA_JS_PATH, N (default per program), REPS (default 5), PROGS (default all of src/).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="${REPO:-/work}"
BUILD="${BUILD:-$REPO/build}"
W="${1:-/tmp/jvm4/p03/ra-elm}"
JAVA="${JAVA:-$BUILD/toolchain/jdk/bin/java}"
JAVAC="${JAVAC:-$BUILD/toolchain/jdk/bin/javac}"
export ECO_JVMC="${ECO_JVMC:-$BUILD/runtime/src/codegen/jvm/eco-jvmc}"
export ECO_JVM_RUNTIME_JAR="${ECO_JVM_RUNTIME_JAR:-$BUILD/jvm/eco-runtime.jar}"
export GUIDA_JS_PATH="${GUIDA_JS_PATH:-$BUILD/compiler/build-xhr/bin/guida.js}"
REPS="${REPS:-5}"
PROGS="${PROGS:-$(cd "$HERE/src" && ls *.elm | sed 's/\.elm$//')}"
# Iterations at N and the calls per iteration (the comments of each program).
declare -A ITERS=([P1Map]=20000 [P2Map8]=20000 [P3Pap]=5000000 [P4Fold]=20000 [P5Handlers]=20000
                  [P6Self]=100000 [P7Adder]=200000 [P8Sort]=2000 [P9Filter]=20000)
declare -A CALLS=([P1Map]=1000 [P2Map8]=1000 [P3Pap]=4 [P4Fold]=1000 [P5Handlers]=1000
                  [P6Self]=200 [P7Adder]=100 [P8Sort]=8700 [P9Filter]=1000)
mkdir -p "$W/src" "$W/tools" "$W/results"
cp -p "$REPO/test/elm/elm.json" "$W/elm.json"
if [ ! -d "$W/eco-home/0.2.0" ]; then
    mkdir -p "$W/eco-home"
    cp -a "$HOME/.eco/0.2.0" "$W/eco-home/0.2.0"
fi
touch "$W/eco-home/0.2.0/packages/registry.dat"
export ECO_HOME="$W/eco-home"
"$JAVAC" -cp "$ECO_JVM_RUNTIME_JAR" -d "$W/tools" "$HERE/AllocWrap.java"
cd "$W"
printf 'pattern\tns/call\tbytes/call\tcalls\tchecksum\n'
for p in $PROGS; do
    n="${N:-${ITERS[$p]}}"
    for k in 1 2; do
        sed "s/ITER/$((n * k))/g" "$HERE/src/$p.elm" > "src/$p.elm"
        rm -rf elm-stuff
        node --stack-size=65500 "$REPO/compiler/bin/index.js" make "src/$p.elm" --output="$W/$p.$k.jar" \
            > "results/$p.$k.make.log" 2>&1
    done
    ts1=() ts2=() bs1=() bs2=() sum=""
    for r in $(seq "$REPS"); do
        for k in 1 2; do
            out=$("$JAVA" -Xss16m -cp "$W/tools:$ECO_JVM_RUNTIME_JAR:$W/$p.$k.jar" AllocWrap 2>&1 >/dev/null)
            ns=$(sed -n 's/^ALLOCWRAP ns=\([0-9]*\) bytes=.*/\1/p' <<< "$out")
            by=$(sed -n 's/^ALLOCWRAP ns=[0-9]* bytes=\([0-9]*\)/\1/p' <<< "$out")
            [ "$k" = 2 ] && sum=$(sed -n 's/^result: //p' <<< "$out")
            if [ "$k" = 1 ]; then ts1+=("$ns"); bs1+=("$by"); else ts2+=("$ns"); bs2+=("$by"); fi
        done
    done
    python3 - "$p" "$n" "${CALLS[$p]}" "$sum" "${ts1[*]}" "${ts2[*]}" "${bs1[*]}" "${bs2[*]}" <<'PY'
import sys, statistics
p, n, c, s = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
t1, t2, b1, b2 = ([int(x) for x in a.split()] for a in sys.argv[5:9])
calls = n * c
ns = statistics.median(b - a for a, b in zip(t1, t2)) / calls
by = statistics.median(b - a for a, b in zip(b1, b2)) / calls
print(f"{p}\t{ns:.2f}\t{by:.1f}\t{calls}\t{s}")
PY
done
