#!/usr/bin/env bash
# jvm-box-census-programs.sh — the run-time box census of the programs outside the E2E runner
# (plans/jvm-phase4-01-box-census.md item 5; from research4 RB-method/run-dyn-{compiler,bench}.sh):
#
#   compiler  the JVM-hosted compiler compiling eco-system/HashTypedTest, once plain (timed) and once
#             under the census agent; the two outputs must be byte-identical (the agent changes nothing)
#   bench     phase 3's three micro-benchmarks (design_docs/jvm-backend/research3/RA-method/bench:
#             BenchRecordFold, BenchListInt, BenchDictInt), compiled under the JVM profile by the
#             JS-hosted compiler, lowered by eco-jvmc and run once under the agent
#
# Each run writes <OUT>/<name>.census.tsv (the agent's per-site TSV, jvm/tools/boxcensus/README.md)
# and prints its totals and top causes (test/scripts/jvm-box-census-report.py).
#
# Usage: test/scripts/jvm-box-census-programs.sh compiler|bench|all [OUT]
#   OUT                default <build>/test-jvm/box-census-programs
# Environment:
#   ECO_COMPILER_JAR   default <build>/compiler/build-jvm/bin/eco-compiler.jar (the last jvm-bootstrap's;
#                      `cmake --build build --target eco-compiler-jar` makes it: ~10 min, ~12 GB)
#   RUNTIME_JAR        default <build>/jvm/eco-runtime.jar;  AGENT_JAR default <build>/jvm/eco-box-census.jar
#   ECO_JVMC           default <build>/runtime/src/codegen/jvm/eco-jvmc;  JAVA default the pinned JDK
#   GUIDA_JS_PATH      default <build>/compiler/build-xhr/bin/guida.js (bench only)
#   ECO_SEED           package cache to seed a private ECO_HOME from (default ~/.eco/0.2.0)
#   CENSUS_OPTS        extra agent options (e.g. stacks=64, events), comma-separated
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${BUILD:-$REPO/build}"
MODE="${1:?usage: jvm-box-census-programs.sh compiler|bench|all [OUT]}"
OUT="${2:-$BUILD/test-jvm/box-census-programs}"
JAVA="${JAVA:-$BUILD/toolchain/jdk/bin/java}"
RUNTIME_JAR="${RUNTIME_JAR:-$BUILD/jvm/eco-runtime.jar}"
AGENT_JAR="${AGENT_JAR:-$BUILD/jvm/eco-box-census.jar}"
ECO_JVMC="${ECO_JVMC:-$BUILD/runtime/src/codegen/jvm/eco-jvmc}"
ECO_COMPILER_JAR="${ECO_COMPILER_JAR:-$BUILD/compiler/build-jvm/bin/eco-compiler.jar}"
GUIDA_JS_PATH="${GUIDA_JS_PATH:-$BUILD/compiler/build-xhr/bin/guida.js}"
ECO_SEED="${ECO_SEED:-$HOME/.eco/0.2.0}"
REPORT="$REPO/test/scripts/jvm-box-census-report.py"
EXTRA="${CENSUS_OPTS:+,$CENSUS_OPTS}"
for f in "$JAVA" "$RUNTIME_JAR" "$AGENT_JAR" "$ECO_SEED"; do
    [ -e "$f" ] || { echo "jvm-box-census-programs: missing $f" >&2; exit 2; }
done
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

seed_home() {   # $1 = ECO_HOME to create
    [ -d "$1/0.2.0" ] || { mkdir -p "$1"; cp -a "$ECO_SEED" "$1/0.2.0"; }
    touch "$1/0.2.0/packages/registry.dat"
}

run_compiler() {
    [ -e "$ECO_COMPILER_JAR" ] || { echo "jvm-box-census-programs: missing $ECO_COMPILER_JAR (target eco-compiler-jar)" >&2; return 2; }
    local R="$OUT/compiler"
    mkdir -p "$R/eco-system"
    seed_home "$R/eco-home"
    cp -p "$REPO/test/eco-system/elm.json" "$R/eco-system/"
    ln -sfn "$REPO/test/eco-system/src" "$R/eco-system/src"
    one() {   # $1 tag, rest: extra JVM options
        local tag="$1"; shift
        rm -rf "$R/eco-system/bc_$tag"
        ( cd "$R/eco-system" && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$R/eco-home" \
          /usr/bin/time -v -o "$R/time-$tag.txt" "$JAVA" -Xmx3g -Xss16m --enable-native-access=ALL-UNNAMED \
          -XX:-DontCompileHugeMethods "$@" -cp "$RUNTIME_JAR:$ECO_COMPILER_JAR" eco.program.Main make src/HashTypedTest.elm \
          --output="$R/HashTypedTest-$tag.mlir" --builddir="bc_$tag" --local-package eco/system="$REPO/system-kernel-cpp" \
          --local-package eco/experimental="$REPO/experimental-kernel-cpp" ) > "$R/$tag.log" 2>&1
    }
    one plain
    one census -javaagent:"$AGENT_JAR=census=$OUT/compiler.census.tsv$EXTRA"
    if cmp -s "$R/HashTypedTest-plain.mlir" "$R/HashTypedTest-census.mlir"; then
        echo "compiler: output identical with and without the agent"
    else
        echo "compiler: OUTPUT DIFFERS with the agent ($R/HashTypedTest-{plain,census}.mlir)" >&2; return 1
    fi
    grep -h 'Elapsed (wall clock)' "$R/time-plain.txt" "$R/time-census.txt" | sed 's/^\s*/  /'
    python3 -I "$REPORT" --label compiler "$OUT/compiler.census.tsv"
}

run_bench() {
    [ -e "$GUIDA_JS_PATH" ] || { echo "jvm-box-census-programs: missing $GUIDA_JS_PATH (target guida)" >&2; return 2; }
    local W="$OUT/bench"
    local B="$REPO/design_docs/jvm-backend/research3/RA-method/bench"
    mkdir -p "$W/src"
    cp -p "$B"/*.elm "$W/src/"
    cp -p "$REPO/test/elm/elm.json" "$W/"
    seed_home "$W/eco-home"
    for b in BenchRecordFold BenchListInt BenchDictInt; do
        ( cd "$W" && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$W/eco-home" GUIDA_JS_PATH="$GUIDA_JS_PATH" \
          node --stack-size=65500 "$REPO/compiler/bin/index.js" make "src/$b.elm" \
          --config="$REPO/test/jvm/eco-jvm-profile.json" --output="$W/$b.mlir" ) > "$W/$b.make.log" 2>&1 \
          || { echo "bench: $b did not compile ($W/$b.make.log)" >&2; return 1; }
        "$ECO_JVMC" "$W/$b.mlir" -o "$W/$b.jar" > "$W/$b.jvmc.log" 2>&1
        ( cd "$W" && "$JAVA" -Xss16m -javaagent:"$AGENT_JAR=census=$OUT/$b.census.tsv$EXTRA" \
          -cp "$RUNTIME_JAR:$W/$b.jar" eco.program.Main ) > "$W/$b.out" 2>&1
        python3 -I "$REPORT" --label "$b" --top 5 "$OUT/$b.census.tsv"
    done
}

case "$MODE" in
    compiler) run_compiler ;;
    bench) run_bench ;;
    all) run_bench; run_compiler ;;
    *) echo "jvm-box-census-programs: mode must be compiler, bench or all" >&2; exit 2 ;;
esac
